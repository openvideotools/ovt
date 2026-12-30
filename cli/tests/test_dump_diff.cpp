// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.507b: `ovt dump --diff <A> <B>` (chapter 12 §12.2.6), run in-process through ovt::cli::run() on edits of the
// §6.10 fixture core/tests/golden/tiny16_hevc.fa (grid.qp[5] = 26 and 27; the fixture itself has 32). Acceptance test
// 1, the input forms and errors of the #1199 ruling, and the `--order decode` move to WI-2.521 (landed with part c).

#include <unistd.h>
#include <zstd.h>

#include <flatbuffers/flatbuffers.h>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "app.h"
#include "completions.h"
#include "output/envelope.h"
#include "output/fb_writer.h"
#include "ovt/status.h"
#include "ovt/syntax.h"
#include "ovt_model_generated.h"
#include "test_env.hpp"

namespace {

namespace fs = std::filesystem;
namespace fb = ovt::fb;
using Bytes = std::vector<std::uint8_t>;
using nlohmann::json;

constexpr std::string_view kQpLine = "grid.qp[5]: 26 != 27\n";

Bytes read_file(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/// The fixture with grid.qp[5] set to @p qp, finished with "OVTA" (size-prefixed when asked).
Bytes fixture_with_qp(std::int16_t qp, bool size_prefixed = false) {
  const Bytes file = read_file(fs::path(OVT_CLI_TEST_CORE_GOLDEN_DIR) / "tiny16_hevc.fa");
  fb::FrameAnalysisT fa;
  flatbuffers::GetRoot<fb::FrameAnalysis>(file.data())->UnPackTo(&fa);
  fa.grid->qp.at(5) = qp;
  flatbuffers::FlatBufferBuilder builder;
  const auto root = fb::FrameAnalysis::Pack(builder, &fa);
  if (size_prefixed) {
    builder.FinishSizePrefixed(root, fb::FrameAnalysisIdentifier());
  } else {
    builder.Finish(root, fb::FrameAnalysisIdentifier());
  }
  const std::span<const std::uint8_t> bytes(builder.GetBufferPointer(), builder.GetSize());
  return {bytes.begin(), bytes.end()};
}

std::string to_json(const Bytes& fa) {
  ovt_Buffer text{};
  REQUIRE(ovt_fb_to_json(fa.data(), fa.size(), "FrameAnalysis", 0, &text) == OVT_OK);
  std::string s(reinterpret_cast<const char*>(text.data), text.size);
  ovt_buffer_free(&text);
  return s;
}

struct Dir {
  fs::path dir;
  Dir() {
    static int n = 0;
    dir = fs::temp_directory_path() / ("ovt_dump_diff_" + std::to_string(::getpid()) + "_" + std::to_string(n++));
    fs::create_directories(dir);
  }
  Dir(const Dir&) = delete;
  Dir& operator=(const Dir&) = delete;
  Dir(Dir&&) = delete;
  Dir& operator=(Dir&&) = delete;
  ~Dir() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  [[nodiscard]] std::string put(const char* name, std::string_view bytes) const {
    const fs::path p = dir / name;
    std::ofstream f(p, std::ios::binary);
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return p.string();
  }
  [[nodiscard]] std::string put(const char* name, const Bytes& bytes) const {
    return put(name, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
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
};

Result run(std::vector<std::string> args) {
  args.insert(args.begin(), "dump");
  std::FILE* out = std::tmpfile();
  std::FILE* err = std::tmpfile();
  REQUIRE((out != nullptr && err != nullptr));
  ovt::cli::Context ctx;
  ctx.out = out;
  ctx.err = err;
  ctx.completions = ovt::cli::embedded_completions();
  ctx.getenv = ovt::cli::testing::isolated_getenv;
  Result r;
  r.code = ovt::cli::run(args, ctx);
  r.out = slurp(out);
  r.err = slurp(err);
  static_cast<void>(std::fclose(out));
  static_cast<void>(std::fclose(err));
  return r;
}

// The text report (json is the default when stdout is not a terminal, §12.1.4).
Result text(std::vector<std::string> args) {
  args.insert(args.end(), {"-f", "text"});
  return run(std::move(args));
}

// Two operands A (qp 26) and B (qp 27) as plain .fa files.
struct Pair {
  Dir d;
  std::string a = d.put("a.fa", fixture_with_qp(26));
  std::string b = d.put("b.fa", fixture_with_qp(27));
};

}  // namespace

TEST_CASE("ovt dump --diff: one grid.qp[5] line, exit 8; identical records exit 0 (WI-1.507b AT1)",
          "[cli][dump][fast]") {
  const Pair p;
  const Result diff = text({"--diff", p.a, p.b});
  CHECK(diff.code == 8);
  CHECK(diff.out == kQpLine);
  CHECK(diff.err.empty());

  const Result same = text({"--diff", p.a, p.a});
  CHECK(same.code == 0);
  CHECK(same.out.empty());

  const Result j = run({"--diff", p.a, p.a, "-f", "json"});
  REQUIRE(j.code == 0);
  const json doc = json::parse(j.out);
  CHECK(doc["command"] == "dump");
  CHECK(doc["result"]["root_type"] == "ovt.fb.FrameAnalysis");
  CHECK(doc["result"]["differences"] == json::array());

  const Result jd = run({"--diff", p.a, p.b, "--json"});
  REQUIRE(jd.code == 8);
  CHECK(json::parse(jd.out)["result"]["differences"] == json::parse(R"([{"path":"grid.qp[5]","a":"26","b":"27"}])"));

  // -o is the report; the run is deterministic (§0.7.5).
  const std::string report = (p.d.dir / "report.txt").string();
  const Result to_file = text({"--diff", p.a, p.b, "-o", report});
  CHECK(to_file.code == 8);
  CHECK(to_file.out.empty());
  const Bytes written = read_file(report);
  CHECK(std::string(written.begin(), written.end()) == kQpLine);
  CHECK(text({"--diff", p.a, p.b}).out == diff.out);
}

TEST_CASE("ovt dump --diff reads .fa.zst, JSON exports, size-prefixed records and fb streams", "[cli][dump][fast]") {
  const Pair p;
  const Bytes b = fixture_with_qp(27);

  Bytes z(ZSTD_compressBound(b.size()));
  const std::size_t zn = ZSTD_compress(z.data(), z.size(), b.data(), b.size(), 3);
  REQUIRE(ZSTD_isError(zn) == 0U);
  z.resize(zn);

  const std::string record = to_json(b);
  const std::string envelope = R"({"schema_version":1,"command":"analyze","result":)" + record + "}";

  const Bytes prefixed = fixture_with_qp(27, true);
  ovt::cli::Envelope env;
  env.command = "analyze";
  const flatbuffers::DetachedBuffer head = ovt::cli::build_envelope_record(env, 1U);
  Bytes stream(ovt::cli::kFbStreamMagic.begin(), ovt::cli::kFbStreamMagic.end());
  const std::span<const std::uint8_t> head_bytes(head.data(), head.size());
  stream.insert(stream.end(), head_bytes.begin(), head_bytes.end());
  stream.insert(stream.end(), prefixed.begin(), prefixed.end());

  for (const std::string& path :
       {p.d.put("b.fa.zst", z), p.d.put("b.json", record), p.d.put("env.json", envelope),
        p.d.put("one.json", "[" + record + "]"), p.d.put("b.sp.fa", prefixed), p.d.put("b.fb", stream)}) {
    const Result r = text({"--diff", p.a, path});
    INFO(path << ": " << r.err);
    CHECK(r.code == 8);
    CHECK(r.out == kQpLine);
    CHECK(r.err.empty());
  }
}

TEST_CASE("ovt dump --diff errors (#1199)", "[cli][dump][fast]") {
  const Pair p;
  const auto check = [&](std::vector<std::string> args, int code, std::string_view needle) {
    const Result r = run(std::move(args));
    INFO(r.err);
    CHECK(r.code == code);
    CHECK(r.err.find(needle) != std::string::npos);
    return r;
  };
  check({"--diff", p.a, (p.d.dir / "missing.fa").string()}, 3, "CLI-0009");
  check({"--diff", p.a, p.d.put("junk.bin", std::string_view("not a record at all"))}, 4, "not a recognised record");
  const std::string two = "[" + to_json(fixture_with_qp(1)) + "," + to_json(fixture_with_qp(2)) + "]";
  check({"--diff", p.a, p.d.put("two.json", two)}, 4, "not a recognised record");
  check({"--diff", p.a, p.d.put("bad.json", std::string_view("{\"frame\":"))}, 5, "not valid JSON");

  // Different root types: one root_type difference, decided before the entry point is called.
  const Result roots = text({"--diff", p.a, p.d.put("i.json", std::string_view(R"({"source_hash":"00"})"))});
  CHECK(roots.code == 8);
  CHECK(roots.out == "root_type: ovt.fb.FrameAnalysis != ovt.fb.StreamIndex\n");
  // AT2's `-f json` form (a gap in WI-1.507b's record, closed with WI-1.507c).
  const Result roots_json = run({"--diff", p.a, (p.d.dir / "i.json").string(), "-f", "json"});
  CHECK(roots_json.code == 8);
  const json diffs = json::parse(roots_json.out).at("result").at("differences");
  CHECK(diffs == json::parse(R"([{"path":"root_type","a":"ovt.fb.FrameAnalysis","b":"ovt.fb.StreamIndex"}])"));

  check({"--diff", p.a, p.b, "-f", "fb"}, 2, "options --diff and --format fb are mutually exclusive");
  check({p.a, "--diff", p.a, p.b}, 2, "options --diff and file are mutually exclusive");
  check({"--diff", p.a, p.b, "--md5"}, 2, "CLI-0006");
  check({"--diff", p.a}, 2, "CLI-0001");
  check({"--md5"}, 2, "file is required");
}

TEST_CASE("ovt dump: --order decode needs an analysis plugin on the playback path (#1199, WI-2.521c)",
          "[cli][dump][fast]") {
  const Pair p;
  for (const auto& args : {std::vector<std::string>{p.a, "--md5", "--order", "decode"},
                           std::vector<std::string>{p.a, "--md5", "--decode-order"}}) {
    const Result r = run(args);
    CHECK(r.code == 2);
    CHECK(r.err.find("CLI-0006") != std::string::npos);
    CHECK(r.err.find("options --order decode and --sw/--hw playback are mutually exclusive") != std::string::npos);
  }
}
