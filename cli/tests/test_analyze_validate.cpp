// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.521b: `ovt analyze --validate` on stored records and the yuview / aom-inspect hand-off (chapter 12 §12.2.8),
// in-process through ovt::cli::run() over the WI-0.093 fixtures of core/tests/golden (tiny16_hevc.fa, tiny32_h264.fa,
// tiny64_av1.fa, tiny16_hevc.index.json). No plugin is loaded: a stored input decodes nothing.
//   "WI-0.086 AT1 (CLI form)": the fixtures validate clean, a seeded V-003 is reported and exits 5.
//   "goldens": cli/tests/golden/analyze/tiny16_hevc.yuview.csv and tiny64_av1.aom-inspect.json, and their equality
//   with the chapter 06 goldens apart from the writer options the core tests set (seq-specs, the version).
//   The #1401 ruling (7999777031) cases: empty directory, a bad member, --plugin, non-AV1 aom-inspect, the
//   source-hash Info line, a mutated record in a cache entry.

#include <unistd.h>

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app.h"
#include "completions.h"
#include "ovt/syntax.h"
#include "ovt/version.h"
#include "ovt_model_generated.h"

namespace {

namespace fs = std::filesystem;
namespace fb = ovt::fb;
using nlohmann::json;

const fs::path kCoreGolden = OVT_CLI_TEST_CORE_GOLDEN_DIR;
const fs::path kGolden = fs::path(OVT_CLI_TEST_GOLDEN_DIR) / "analyze";

std::string read_all(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write_all(const fs::path& p, std::string_view bytes) {
  fs::create_directories(p.parent_path());
  std::ofstream f(p, std::ios::binary);
  f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::string slurp(std::FILE* f) {
  std::string s;
  std::rewind(f);
  for (int c = std::fgetc(f); c != EOF; c = std::fgetc(f)) {
    s.push_back(static_cast<char>(c));
  }
  return s;
}

struct Scratch {
  fs::path dir;
  Scratch() {
    static int n = 0;
    dir =
        fs::temp_directory_path() / ("ovt_analyze_validate_" + std::to_string(::getpid()) + "_" + std::to_string(n++));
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
};

struct Result {
  int code = -1;
  std::string out;
  std::string err;
};

// Runs `ovt analyze <args>`.
Result analyze(const std::vector<std::string>& args) {
  std::FILE* out = std::tmpfile();
  std::FILE* err = std::tmpfile();
  REQUIRE((out != nullptr && err != nullptr));
  ovt::cli::Context ctx;
  ctx.out = out;
  ctx.err = err;
  ctx.completions = ovt::cli::embedded_completions();
  ctx.getenv = [](const std::string&) -> std::optional<std::string> { return std::nullopt; };
  std::vector<std::string> argv = {"analyze"};
  argv.insert(argv.end(), args.begin(), args.end());
  Result r;
  r.code = ovt::cli::run(argv, ctx);
  r.out = slurp(out);
  r.err = slurp(err);
  static_cast<void>(std::fclose(out));
  static_cast<void>(std::fclose(err));
  return r;
}

std::string fixture(std::string_view name) {
  return (kCoreGolden / name).string();
}

// The fixture rebuilt by `mutate` (object API), as a plain OVTA buffer.
std::string mutated(std::string_view name, const std::function<void(fb::FrameAnalysisT&)>& mutate) {
  const std::string bytes = read_all(kCoreGolden / name);
  const std::unique_ptr<fb::FrameAnalysisT> t(flatbuffers::GetRoot<fb::FrameAnalysis>(bytes.data())->UnPack());
  mutate(*t);
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::FrameAnalysis::Pack(fbb, t.get()), fb::FrameAnalysisIdentifier());
  return {reinterpret_cast<const char*>(fbb.GetBufferPointer()), fbb.GetSize()};
}

// V-003: one grid vector a value short.
void short_qp(fb::FrameAnalysisT& t) {
  REQUIRE(t.grid);
  REQUIRE_FALSE(t.grid->qp.empty());
  t.grid->qp.pop_back();
}

// A cache entry for tiny16_hevc: <hash>/index.fb, meta.json and frames/00000000.fa.
fs::path cache_entry(const fs::path& root, const std::string& record) {
  const json idx = json::parse(read_all(kCoreGolden / "tiny16_hevc.index.json"));
  ovt_Buffer b{nullptr, 0};
  REQUIRE(ovt_json_to_fb(idx.dump().c_str(), "ovt.fb.StreamIndex", &b) == OVT_OK);
  const std::unique_ptr<fb::StreamIndexT> t(flatbuffers::GetRoot<fb::StreamIndex>(b.data)->UnPack());
  ovt_buffer_free(&b);
  flatbuffers::FlatBufferBuilder fbb;  // as the cache writes it: size-prefixed, identifier OVTI (§6.7.1)
  fbb.FinishSizePrefixed(fb::StreamIndex::Pack(fbb, t.get()), "OVTI");
  const std::string index(reinterpret_cast<const char*>(fbb.GetBufferPointer()), fbb.GetSize());
  // The entry is named by the source hash the fixture's plane blob ids carry (and meta.json agrees), which #1401
  // point 7 prefers over index.fb's own (the fixtures were made apart).
  const auto* fa = flatbuffers::GetRoot<fb::FrameAnalysis>(record.data());
  REQUIRE(fa->planes() != nullptr);
  REQUIRE_FALSE(fa->planes()->empty());
  const std::string blob = fa->planes()->Get(0)->blob_id()->str();
  const std::string hex = blob.substr(0, blob.find('/'));
  REQUIRE(hex.size() == 64);
  const fs::path entry = root / hex;
  write_all(entry / "index.fb", index);
  write_all(entry / "meta.json", json{{"source_hash", hex}}.dump());
  write_all(entry / "frames" / "00000000.fa", record);
  return entry;
}

json envelope(const Result& r) {
  INFO(r.err);
  return json::parse(r.out);
}

// OVT_UPDATE_GOLDEN=1 rewrites the golden instead of reading it (as cli/tests/golden_runner.py does).
std::string golden(const fs::path& path, const std::string& actual) {
  const char* update = std::getenv("OVT_UPDATE_GOLDEN");  // NOLINT(concurrency-mt-unsafe): read once per test
  if (update != nullptr && std::string_view(update) == "1") {
    write_all(path, actual);
  }
  return read_all(path);
}

bool has_diag(const json& diags, std::string_view code, std::string_view text) {
  return std::ranges::any_of(diags, [&](const json& d) {
    return d.value("code", "") == code && d.value("message", "").find(text) != std::string::npos;
  });
}

}  // namespace

TEST_CASE("WI-0.086 AT1 (CLI form): ovt analyze --validate reports the seeded V-nnn violations",
          "[cli][analyze][fast]") {
  for (const char* name : {"tiny16_hevc.fa", "tiny32_h264.fa", "tiny64_av1.fa"}) {
    INFO(name);
    const Result r = analyze({"--validate", fixture(name), "-f", "json"});
    CHECK(r.code == 0);
    const json doc = envelope(r);
    CHECK(doc["status"] == "OK");
    REQUIRE(doc["result"].size() == 1);
    CHECK(doc["result"][0].value("diagnostics", json::array()).empty());
    CHECK(has_diag(doc["diagnostics"], "CLI-0013", "validated 1 record(s) from"));
  }
  const Scratch s;
  write_all(s.dir / "bad.fa", mutated("tiny16_hevc.fa", short_qp));
  const Result bad = analyze({"--validate", (s.dir / "bad.fa").string(), "-f", "json"});
  CHECK(bad.code == 5);  // CORRUPT; the record is still written
  const json doc = envelope(bad);
  REQUIRE(doc["result"].size() == 1);
  const json& found = doc["result"][0]["diagnostics"];
  REQUIRE_FALSE(found.empty());
  CHECK(found[0]["code"] == "MDL-VAL-0003");
  CHECK(found[0]["message"].get<std::string>().starts_with("V-003"));
}

TEST_CASE("analyze --validate: stored inputs and the #1401 ruling", "[cli][analyze][fast]") {
  const Scratch s;
  // A lone .fa: the source hash cannot be checked, and the run says so.
  const Result lone = analyze({"--validate", fixture("tiny16_hevc.fa"), "-f", "text"});
  CHECK(lone.code == 0);
  CHECK(lone.err.find("CLI-0014 source hash not checked: no StreamIndex for a stored input") != std::string::npos);
  CHECK(lone.err.find("CLI-0013 validated 1 record(s) from") != std::string::npos);

  // Zero records is never success (1a).
  fs::create_directories(s.dir / "empty");
  const Result empty = analyze({"--validate", (s.dir / "empty").string(), "-f", "json"});
  CHECK(empty.code == 4);
  CHECK(empty.err.find("CLI-0009") != std::string::npos);
  CHECK(empty.err.find("no records") != std::string::npos);

  // A *.fa member that is not a record: exit 4 after the others are validated (1b); other files are ignored.
  write_all(s.dir / "mixed" / "a.fa", read_all(kCoreGolden / "tiny16_hevc.fa"));
  write_all(s.dir / "mixed" / "b.fa", "not a record");
  write_all(s.dir / "mixed" / "notes.txt", "ignored");
  const Result mixed = analyze({"--validate", (s.dir / "mixed").string(), "-f", "json"});
  CHECK(mixed.code == 4);
  const json mdoc = envelope(mixed);
  CHECK(mdoc["result"].size() == 1);
  CHECK(has_diag(mdoc["diagnostics"], "CLI-0009", "b.fa: "));
  CHECK(has_diag(mdoc["diagnostics"], "CLI-0013", "validated 1 record(s)"));

  // Two records with one decode index in a plain directory (1d).
  write_all(s.dir / "dup" / "x.fa", read_all(kCoreGolden / "tiny16_hevc.fa"));
  write_all(s.dir / "dup" / "y.fa", read_all(kCoreGolden / "tiny16_hevc.fa"));
  CHECK(analyze({"--validate", (s.dir / "dup").string(), "-f", "json"}).code == 4);

  // Selectors and --plugin mean nothing for a stored input (2).
  const Result plugin = analyze({"--validate", fixture("tiny16_hevc.fa"), "--plugin", "de265", "-f", "json"});
  CHECK(plugin.code == 2);
  CHECK(plugin.err.find("CLI-0006 options --plugin and a stored input are mutually exclusive") != std::string::npos);
  CHECK(analyze({"--validate", fixture("tiny16_hevc.fa"), "--frame", "0"}).code == 2);
  CHECK(analyze({"--validate", fixture("tiny16_hevc.fa"), "--all"}).code == 2);

  // aom-inspect on stored records that are not AV1 (4); yuview without a StreamIndex (3).
  const Result hevc = analyze({"--validate", fixture("tiny16_hevc.fa"), "-f", "aom-inspect"});
  CHECK(hevc.code == 2);
  CHECK(hevc.err.find("CLI-0001 format aom-inspect is only for AV1") != std::string::npos);
  // The codec comes from the validator's rule, so an AV1 record without blocks[] is AV1, not "not AV1"; the writer
  // needs blocks[], so it is unsupported (4). An HEVC + AV1 directory is a mixed input (4), whichever sorts first.
  const auto no_blocks = [](fb::FrameAnalysisT& t) {
    t.blocks.clear();
    t.grid.reset();
  };
  write_all(s.dir / "av1nb" / "a.fa", mutated("tiny64_av1.fa", no_blocks));
  const Result nb = analyze({"--validate", (s.dir / "av1nb").string(), "-f", "aom-inspect"});
  CHECK(nb.code == 4);
  CHECK(nb.err.find("only for AV1") == std::string::npos);
  CHECK(nb.err.find("has no blocks[]") != std::string::npos);
  for (const int av1_index : {0, 1}) {
    const fs::path dir = s.dir / fmt::format("hevc_av1_{}", av1_index);
    write_all(dir / "a.fa", mutated("tiny16_hevc.fa", [&](fb::FrameAnalysisT& t) {
                REQUIRE((t.frame && t.frame->id));
                *t.frame->id = fb::FrameId(1 - av1_index, t.frame->id->display_index());
              }));
    write_all(dir / "b.fa", mutated("tiny64_av1.fa", [&](fb::FrameAnalysisT& t) {
                REQUIRE((t.frame && t.frame->id));
                *t.frame->id = fb::FrameId(av1_index, t.frame->id->display_index());
              }));
    const Result mix = analyze({"--validate", dir.string(), "-f", "aom-inspect"});
    CHECK(mix.code == 4);
    CHECK(mix.err.find("records of more than one codec") != std::string::npos);
  }
  const Result noindex = analyze({"--validate", fixture("tiny16_hevc.fa"), "-f", "yuview"});
  CHECK(noindex.code == 2);
  CHECK(noindex.err.find("needs a cache entry (index.fb)") != std::string::npos);

  // A mutated record in a cache entry: exit 5, and the entry's source hash is checked (no CLI-0014).
  const fs::path entry = cache_entry(s.dir / "cache", mutated("tiny16_hevc.fa", short_qp));
  const Result corrupt = analyze({"--validate", entry.string(), "-f", "json"});
  CHECK(corrupt.code == 5);
  const json cdoc = envelope(corrupt);
  CHECK_FALSE(has_diag(cdoc["diagnostics"], "CLI-0014", ""));
  CHECK(has_diag(cdoc["result"][0]["diagnostics"], "MDL-VAL-0003", "V-003"));

  // An `fb` stream of records: what `ovt analyze -f fb` writes reads back.
  const Result asfb = analyze({"--validate", fixture("tiny32_h264.fa"), "-f", "fb", "-o", (s.dir / "x.fb").string()});
  REQUIRE(asfb.code == 0);
  const Result again = analyze({"--validate", (s.dir / "x.fb").string(), "-f", "json"});
  CHECK(again.code == 0);
  CHECK(envelope(again)["result"].size() == 1);
  // An envelope with no record after it is zero records (1a).
  const std::string head = read_all(s.dir / "x.fb");
  std::uint32_t env_size = 0;
  std::memcpy(&env_size, &head[8], 4);
  write_all(s.dir / "head.fb", std::string_view(head).substr(0, 8 + 4 + env_size));
  CHECK(analyze({"--validate", (s.dir / "head.fb").string(), "-f", "json"}).code == 4);
}

TEST_CASE("analyze goldens: yuview and aom-inspect through the chapter 06 writers", "[cli][analyze][golden][fast]") {
  const Scratch s;
  // yuview: the cache entry's StreamIndex gives the codec; the writer's defaults (empty basename, fps 0).
  const fs::path entry = cache_entry(s.dir / "cache", read_all(kCoreGolden / "tiny16_hevc.fa"));
  const Result yuview = analyze({"--validate", entry.string(), "-f", "yuview"});
  INFO(yuview.err);
  REQUIRE(yuview.code == 0);
  CHECK(yuview.out == golden(kGolden / "tiny16_hevc.yuview.csv", yuview.out));
  // The same bytes as the chapter 06 golden apart from its seq-specs line (basename tiny16, 25 fps there).
  const auto drop_seq_specs = [](std::string text) {
    const std::size_t at = text.find("%;seq-specs;");
    REQUIRE(at != std::string::npos);
    return text.erase(at, text.find('\n', at) - at);
  };
  CHECK(drop_seq_specs(yuview.out) == drop_seq_specs(read_all(kCoreGolden / "tiny16_hevc.csv")));
  CHECK(analyze({"--validate", entry.string(), "-f", "yuview"}).out == yuview.out);  // deterministic
  // --yuview-types selects types by name (#1401 point 6); --yuview-poc-column poc is accepted.
  const Result qp = analyze({"--validate", entry.string(), "-f", "yuview", "--yuview-types", "qp,OVT_BlockGrid_CU"});
  REQUIRE(qp.code == 0);
  CHECK(qp.out.find(";OVT_QP;") != std::string::npos);
  CHECK(qp.out.find(";OVT_BlockGrid_CU;") != std::string::npos);
  CHECK(qp.out.find(";OVT_PredMode;") == std::string::npos);
  CHECK(analyze({"--validate", entry.string(), "-f", "yuview", "--yuview-poc-column", "poc"}).code == 0);
  // Numeric ids are bounded by §6.8.2 (23 names, then OVT_BlockGrid_MB .. OVT_BlockGrid_TXB: ids 0..31).
  CHECK(analyze({"--validate", entry.string(), "-f", "yuview", "--yuview-types", "1,31"}).code == 0);
  CHECK(analyze({"--validate", entry.string(), "-f", "yuview", "--yuview-types", "32"})
            .err.find("CLI-0001 option '--yuview-types': unknown statistics type '32'") != std::string::npos);

  // aom-inspect: decode order, the product version in "configString" (masked as @OVT_VERSION@ in the golden).
  const Result aom = analyze({"--validate", fixture("tiny64_av1.fa"), "-f", "aom-inspect"});
  INFO(aom.err);
  REQUIRE(aom.code == 0);
  const auto masked = [](std::string text, std::string_view version) {
    const std::string from = "ovt " + std::string(version) + ";";
    const std::size_t at = text.find(from);
    REQUIRE(at != std::string::npos);
    return text.replace(at, from.size(), "ovt @OVT_VERSION@;");
  };
  const std::string version = ovt_version_string();
  CHECK(masked(aom.out, version) == golden(kGolden / "tiny64_av1.aom-inspect.json", masked(aom.out, version)));
  CHECK(masked(aom.out, version) == masked(read_all(kCoreGolden / "tiny64_av1.inspect.json"), "0.0.0"));
  CHECK(json::parse(aom.out).is_array());  // `[`, the objects, `null`, `]`
}
