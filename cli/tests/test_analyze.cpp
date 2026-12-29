// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.521a: `ovt analyze` (chapter 12 §12.2.8) run in-process through ovt::cli::run() over the mock analysis plugin
// of core/tests/analysis/mock_plugin (H264; grid qp + bits_x8 per frame, one root block) and the H.264 B-pyramid seed
// of the index_builder fuzz target (a seed is the stream with one selector byte in front; display order 0 1 2 3 4 5 =
// decode order 0 3 2 4 1 6). Acceptance test 3 = "AT3: --fields qp". The rulings are those of #1289.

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
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "app.h"
#include "completions.h"
#include "output/cell_csv.h"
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

// The stream of the B-pyramid seed in a scratch directory.
struct Stream {
  fs::path dir;
  std::string file;
  Stream() {
    static int n = 0;
    dir = fs::temp_directory_path() / ("ovt_analyze_" + std::to_string(::getpid()) + "_" + std::to_string(n++));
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

struct Result {
  int code = -1;
  std::string out;
  std::string err;
};

// Runs `ovt --plugin-dir <mock> analyze <file> <args>`.
Result analyze(const Stream& s, const std::vector<std::string>& args) {
  std::FILE* out = std::tmpfile();
  std::FILE* err = std::tmpfile();
  REQUIRE((out != nullptr && err != nullptr));
  ovt::cli::Context ctx;
  ctx.out = out;
  ctx.err = err;
  ctx.completions = ovt::cli::embedded_completions();
  ctx.getenv = [](const std::string&) -> std::optional<std::string> { return std::nullopt; };
  std::vector<std::string> argv = {"--plugin-dir", std::string(OVT_MOCK_PLUGIN_ROOT) + "/mock", "analyze", s.file};
  argv.insert(argv.end(), args.begin(), args.end());
  Result r;
  r.code = ovt::cli::run(argv, ctx);
  r.out = slurp(out);
  r.err = slurp(err);
  static_cast<void>(std::fclose(out));
  static_cast<void>(std::fclose(err));
  return r;
}

json result_of(const Result& r) {
  INFO(r.err);
  REQUIRE(r.code == 0);
  const json doc = json::parse(r.out);
  CHECK(doc["command"] == "analyze");
  CHECK(doc["status"] == "OK");
  return doc["result"];
}

std::vector<int> decode_indices(const json& result) {
  std::vector<int> v;
  for (const json& fa : result) {
    v.push_back(fa["frame"]["id"]["decode_index"].get<int>());
  }
  return v;
}

// The size-prefixed records after the 8-byte magic of an OVT FlatBuffer stream.
std::vector<std::string_view> fb_records(const std::string& s) {
  REQUIRE(s.size() >= 8);
  REQUIRE(s.compare(0, 8, std::string("OVTFBS\x01\x00", 8)) == 0);
  std::vector<std::string_view> recs;
  std::size_t pos = 8;
  while (pos + 4 <= s.size()) {
    std::uint32_t len = 0;
    std::memcpy(&len, &s[pos], 4);
    REQUIRE(pos + 4 + len <= s.size());
    recs.push_back(std::string_view(s).substr(pos, 4 + std::size_t{len}));
    pos += 4 + len;
  }
  CHECK(pos == s.size());
  return recs;
}

bool usage_error(const Result& r, std::string_view code) {
  return r.code == 2 && r.err.find(code) != std::string::npos;
}

}  // namespace

TEST_CASE("WI-2.521 AT3: --fields qp leaves only cells_w, cells_h and qp in grid", "[cli][analyze][fast]") {
  const Stream s;
  const json result = result_of(analyze(s, {"--frame", "2", "--fields", "qp", "-f", "json"}));
  REQUIRE(result.size() == 1);
  const json& grid = result[0]["grid"];
  std::set<std::string> keys;  // nlohmann::json keeps keys sorted
  for (const auto& [k, v] : grid.items()) {
    keys.insert(k);
  }
  CHECK(keys == std::set<std::string>{"cells_w", "cells_h", "qp"});
  CHECK(grid["qp"].size() == grid["cells_w"].get<std::size_t>() * grid["cells_h"].get<std::size_t>());

  // Without --fields the mock's bits_x8 is there, so the filter is what removed it.
  const json all = result_of(analyze(s, {"--frame", "2", "-f", "json"}));
  CHECK(all[0]["grid"].contains("bits_x8"));
  // The --grid alias is the same option.
  CHECK(result_of(analyze(s, {"--frame", "2", "--grid", "qp", "-f", "json"})) == result);
}

TEST_CASE("analyze: frames are emitted in --order, the reorder window holds only what waits", "[cli][analyze][fast]") {
  const Stream s;
  CHECK(decode_indices(result_of(analyze(s, {"--range", "0-5", "-f", "json"}))) == std::vector<int>{0, 3, 2, 4, 1, 6});
  CHECK(decode_indices(result_of(analyze(s, {"--frames", "0-3", "--order", "decode", "-f", "json"}))) ==
        std::vector<int>{0, 1, 2, 3});
  CHECK(decode_indices(result_of(analyze(s, {"--range", "0-3", "--include-hidden", "-f", "json"}))) ==
        std::vector<int>{0, 1, 2, 3});
  // --frame and --range are unioned; frames between the RAP and a selected frame are decoded, not emitted.
  CHECK(decode_indices(result_of(analyze(s, {"--frame", "4", "--range", "1", "-f", "json"}))) ==
        std::vector<int>{3, 1});
  // Sparse selections inside one GOP are one analysis span (#1296 review): every:2 equals the --frame union.
  // Whole records: since #1301 a record no longer depends on the decode span it came from (#1298).
  CHECK(result_of(analyze(s, {"--range", "every:2", "--order", "decode", "-f", "json"})) ==
        result_of(analyze(s, {"--frame", "0", "--frame", "2", "--frame", "4", "--frame", "6", "--frame", "8", "--frame",
                              "10", "--order", "decode", "-f", "json"})));
  const json every = result_of(analyze(s, {"--all", "-f", "json"}));
  CHECK(every.size() == result_of(analyze(s, {"--range", "all", "-f", "json"})).size());
  CHECK(every.size() > 6);
}

TEST_CASE("analyze -f fb: envelope with the record count, then size-prefixed OVTA records", "[cli][analyze][fast]") {
  const Stream s;
  const Result r = analyze(s, {"--range", "0-3", "--no-blocks", "-f", "fb", "-o", (s.dir / "a.fb").string()});
  INFO(r.err);
  REQUIRE(r.code == 0);
  const std::string bytes = read_all(s.dir / "a.fb");
  const std::vector<std::string_view> recs = fb_records(bytes);
  REQUIRE(recs.size() == 5);
  const auto* env = flatbuffers::GetSizePrefixedRoot<ovt::fb::CliEnvelope>(recs[0].data());
  CHECK(env->record_count() == 4);
  CHECK(env->command()->string_view() == "analyze");
  for (std::size_t i = 1; i < recs.size(); ++i) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(recs[i].data());
    CHECK(flatbuffers::BufferHasIdentifier(p, ovt::fb::FrameAnalysisIdentifier(), true));
    flatbuffers::Verifier v(p, recs[i].size());
    CHECK(ovt::fb::VerifySizePrefixedFrameAnalysisBuffer(v));
    const auto* fa = ovt::fb::GetSizePrefixedFrameAnalysis(p);
    CHECK(fa->blocks() == nullptr);  // --no-blocks
    CHECK(fa->grid() != nullptr);
  }
  // Determinism (§0.7.5): a second run writes the same bytes.
  const Result again = analyze(s, {"--range", "0-3", "--no-blocks", "-f", "fb", "-o", (s.dir / "b.fb").string()});
  REQUIRE(again.code == 0);
  CHECK(read_all(s.dir / "b.fb") == bytes);
}

TEST_CASE("analyze -f csv: one row per cell; mv rows with --csv-rows mv and mv-csv", "[cli][analyze][fast]") {
  const Stream s;
  const json result = result_of(analyze(s, {"--range", "0-1", "-f", "json"}));
  std::size_t cells = 0;
  for (const json& fa : result) {
    cells += fa["grid"]["cells_w"].get<std::size_t>() * fa["grid"]["cells_h"].get<std::size_t>();
  }
  const Result csv = analyze(s, {"--range", "0-1", "-f", "csv"});
  REQUIRE(csv.code == 0);
  const std::string header =
      "decode_index,display_index,cx,cy,block_id,partition_id,pred,qp,intra_mode_y,intra_mode_c,mv0_x,mv0_y,mv1_x,"
      "mv1_y,ref0,ref1,tx_log2_w,tx_log2_h,tx_type,cbf,bits_x8,deblock_bs_v,deblock_bs_h,filter_idx\n";
  REQUIRE(csv.out.compare(0, header.size(), header) == 0);
  std::size_t lines = 0;
  for (const char c : csv.out) {
    lines += c == '\n' ? 1 : 0;
  }
  CHECK(lines == cells + 1);
  // The first row: decode 0, display 0, cell (0,0); the vectors the mock lacks are empty cells.
  const std::string first = csv.out.substr(header.size(), csv.out.find('\n', header.size()) - header.size());
  const int qp = result[0]["grid"]["qp"][0].get<int>();
  const int bits = result[0]["grid"]["bits_x8"][0].get<int>();
  CHECK(first == "0,0,0,0,,,," + std::to_string(qp) + ",,,,,,,,,,,,," + std::to_string(bits) + ",,,");
  // Display 1 is decode 3.
  CHECK(csv.out.find("\n3,1,0,0,") != std::string::npos);
  // --fields qp empties the bits_x8 column but keeps the column set.
  const Result narrow = analyze(s, {"--range", "0", "--fields", "qp", "-f", "csv"});
  REQUIRE(narrow.code == 0);
  CHECK(narrow.out.find("\n0,0,0,0,,,," + std::to_string(qp) + ",,,,,,,,,,,,,,,,\n") != std::string::npos);

  const std::string mv_header = "decode_index,display_index,x,y,w,h,list,ref,mv_x,mv_y,mvd_x,mvd_y,predictor,flags\n";
  const Result mv = analyze(s, {"--range", "0-1", "-f", "mv-csv"});
  REQUIRE(mv.code == 0);
  CHECK(mv.out == mv_header);  // the mock has no motion vectors
  const Result rows = analyze(s, {"--range", "0-1", "-f", "csv", "--csv-rows", "mv"});
  REQUIRE(rows.code == 0);
  CHECK(rows.out == mv.out);
}

TEST_CASE("analyze -f text: one summary row per frame", "[cli][analyze][fast]") {
  const Stream s;
  const Result r = analyze(s, {"--range", "0-2", "-f", "text"});
  INFO(r.err);
  REQUIRE(r.code == 0);
  CHECK(r.out.starts_with("display_index  decode_index  type"));
  std::size_t lines = 0;
  for (const char c : r.out) {
    lines += c == '\n' ? 1 : 0;
  }
  CHECK(lines == 4);
}

TEST_CASE("analyze: usage errors and the formats of later parts", "[cli][analyze][fast]") {
  const Stream s;
  CHECK(usage_error(analyze(s, {"-f", "json"}), "CLI-0006 one of --frame, --range, --frames or --all is required"));
  CHECK(
      usage_error(analyze(s, {"--all", "--frame", "1"}), "CLI-0006 options --all and --frame are mutually exclusive"));
  CHECK(usage_error(analyze(s, {"--all", "--frames", "1"}),
                    "CLI-0006 options --all and --frames are mutually exclusive"));
  CHECK(
      usage_error(analyze(s, {"--all", "--range", "1"}), "CLI-0006 options --all and --range are mutually exclusive"));
  CHECK(usage_error(analyze(s, {"--frame", "500"}), "CLI-0003 bad selector '--frame': index 500 > last frame"));
  CHECK(usage_error(analyze(s, {"--range", "400-500"}), "CLI-0003"));
  CHECK(usage_error(analyze(s, {"--range", "x-y"}), "CLI-0003"));
  CHECK(usage_error(analyze(s, {"--frame", "0", "--fields", "qp,nope"}),
                    "CLI-0001 option '--fields': unknown CellGrid vector 'nope'"));
  CHECK(usage_error(analyze(s, {"--frame", "0", "--fields", "qp", "-f", "yuview"}),
                    "CLI-0006 options --fields and --format yuview are mutually exclusive"));
  CHECK(usage_error(analyze(s, {"--frame", "0", "--no-mvs", "-f", "aom-inspect"}), "CLI-0006 options --no-mvs and"));
  CHECK(usage_error(analyze(s, {"--frame", "0", "--csv-rows", "mv", "-f", "json"}),
                    "CLI-0006 options --csv-rows and --format json are mutually exclusive"));
  CHECK(usage_error(analyze(s, {"--frame", "0", "--csv-rows", "cell", "-f", "mv-csv"}), "CLI-0006"));
  // The part-c flag is not registered yet (CLI-0001).
  for (const char* later : {"--planes"}) {
    CHECK(usage_error(analyze(s, {"--frame", "0", later, "x"}), "CLI-0001"));
  }

  // aom-inspect is only for AV1 (§12.1.4, #1401 point 4); the YUView flags only go with yuview.
  CHECK(usage_error(analyze(s, {"--frame", "0", "-f", "aom-inspect"}),
                    "CLI-0001 format aom-inspect is only for AV1; the stream is H264"));
  CHECK(usage_error(analyze(s, {"--frame", "0", "--yuview-types", "QP", "-f", "json"}),
                    "CLI-0006 options --yuview-types and --format json are mutually exclusive"));
  CHECK(usage_error(analyze(s, {"--frame", "0", "--yuview-poc-column", "poc", "-f", "csv"}), "CLI-0006"));
  CHECK(usage_error(analyze(s, {"--frame", "0", "--yuview-types", "QP,Nope", "-f", "yuview"}),
                    "CLI-0001 option '--yuview-types': unknown statistics type 'Nope'"));

  const Result missing = analyze(s, {"--frame", "0", "--plugin", "nosuch", "-f", "json"});
  CHECK(missing.code == 6);
  CHECK(missing.err.find("CLI-0008") != std::string::npos);
  CHECK(missing.err.find("plugin 'nosuch' not found; installed: mock") != std::string::npos);
  // An explicit plugin that exists is accepted.
  CHECK(analyze(s, {"--frame", "0", "--plugin", "mock", "-f", "json"}).code == 0);
}

TEST_CASE("analyze --validate and -f yuview on a stream", "[cli][analyze][fast]") {
  const Stream s;
  // The mock records are valid: --validate adds nothing and exits 0; the records are those of a plain run.
  const Result plain = analyze(s, {"--range", "0-5", "-f", "json"});
  const Result checked = analyze(s, {"--range", "0-5", "--validate", "-f", "json"});
  INFO(checked.err);
  CHECK(checked.code == 0);
  CHECK(result_of(checked) == result_of(plain));
  // yuview holds the records and writes one file (display order; §12.2.8).
  const Result yuview = analyze(s, {"--range", "0-5", "-f", "yuview"});
  CHECK(yuview.code == 0);
  CHECK(yuview.out.starts_with("%;syntax-version;v1.2\n"));
  CHECK(analyze(s, {"--range", "0-5", "-f", "yuview"}).out == yuview.out);
}

// WI-1.516 (FR-CLI-106): `ovt analyze -` spools stdin and gives the same output as the same file read by path.
// Only the input name (`-` against the path) and the source hash, which covers the modification time (§6.2.8), differ.
TEST_CASE("analyze -: stdin gives the same output as the path and leaves no spool file",
          "[cli][analyze][stdin][fast]") {
  const Stream s;
  const fs::path cache = s.dir / "cache";
  const std::string bytes = read_all(s.file);

  const auto run_with = [&](const std::vector<std::string>& args, bool from_stdin) {
    std::FILE* in = std::tmpfile();
    std::FILE* out = std::tmpfile();
    std::FILE* err = std::tmpfile();
    REQUIRE((in != nullptr && out != nullptr && err != nullptr));
    REQUIRE(std::fwrite(bytes.data(), 1, bytes.size(), in) == bytes.size());
    std::rewind(in);
    ovt::cli::Context ctx;
    ctx.in = in;
    ctx.out = out;
    ctx.err = err;
    ctx.completions = ovt::cli::embedded_completions();
    ctx.getenv = [](const std::string&) -> std::optional<std::string> { return std::nullopt; };
    std::vector<std::string> argv = {"--plugin-dir", std::string(OVT_MOCK_PLUGIN_ROOT) + "/mock",
                                     "--cache-dir",  cache.string(),
                                     "analyze",      from_stdin ? std::string("-") : s.file};
    argv.insert(argv.end(), args.begin(), args.end());
    Result r;
    r.code = ovt::cli::run(argv, ctx);
    r.out = slurp(out);
    r.err = slurp(err);
    static_cast<void>(std::fclose(in));
    static_cast<void>(std::fclose(out));
    static_cast<void>(std::fclose(err));
    return r;
  };
  const auto normalised = [](const Result& r) {
    INFO(r.err);
    json doc = json::parse(r.out);
    REQUIRE(doc.contains("input"));
    doc["input"]["path"] = "<input>";
    doc["input"]["source_hash"] = "<hash>";
    return doc.dump();
  };

  const std::vector<std::string> args = {"--all", "--fields", "qp", "-f", "json"};
  const Result piped = run_with(args, true);
  std::vector<std::string> by_path_args = args;
  by_path_args.emplace_back("--no-cache");
  const Result by_path = run_with(by_path_args, false);

  CHECK(piped.code == by_path.code);
  CHECK(piped.code == 0);
  CHECK(json::parse(piped.out)["input"]["path"] == "-");
  CHECK(piped.err.find("stdin-") == std::string::npos);
  CHECK(normalised(piped) == normalised(by_path));
  // Nothing is left anywhere in the cache folder: no spool file, no cache entry under a temporary path.
  std::vector<fs::path> left;
  std::error_code ec;
  for (const auto& e : fs::recursive_directory_iterator(cache, ec)) {
    if (e.is_regular_file()) {
      left.push_back(e.path());
    }
  }
  CHECK(left.empty());
}

namespace {

// A record of a 2 x 2 cell grid with no values: frame `shown`, the virtual root and `children` blocks under it.
std::vector<uint8_t> grid_record(bool shown, int children) {
  ovt::fb::FrameAnalysisT fa;
  fa.schema_version = 1;
  fa.frame = std::make_unique<ovt::fb::FrameInfoT>();
  fa.frame->id = std::make_unique<ovt::fb::FrameId>(7, shown ? 3 : -1);
  fa.frame->shown = shown;
  fa.grid = std::make_unique<ovt::fb::CellGridT>();
  fa.grid->cells_w = 2;
  fa.grid->cells_h = 2;
  for (int i = 0; i <= children; ++i) {
    auto b = std::make_unique<ovt::fb::BlockT>();
    b->id = static_cast<uint32_t>(i);
    b->parent = i == 0 ? -1 : 0;
    fa.blocks.push_back(std::move(b));
  }
  flatbuffers::FlatBufferBuilder fbb;
  ovt::fb::FinishFrameAnalysisBuffer(fbb, ovt::fb::FrameAnalysis::Pack(fbb, &fa));
  const std::span<const uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
  return {bytes.begin(), bytes.end()};
}

std::size_t csv_lines(const std::vector<uint8_t>& record) {
  std::FILE* f = std::tmpfile();
  REQUIRE(f != nullptr);
  ovt::cli::AnalysisCsvWriter w(f, ovt::cli::CsvRows::Cell);
  w.begin();
  w.frame(*ovt::fb::GetFrameAnalysis(record.data()), 7, -1);
  REQUIRE(w.finish());
  std::rewind(f);
  std::size_t lines = 0;
  for (int c = std::fgetc(f); c != EOF; c = std::fgetc(f)) {
    lines += c == '\n' ? 1 : 0;
  }
  (void)std::fclose(f);
  return lines;
}

}  // namespace

// #1903 (§7.5.3 A5, #1901): a frame the decoder does not output (ANA-0011) is shown = false with the virtual root as
// its only block: no cell rows, only the header. A shown frame, or a hidden frame with a block tree (AV1), keeps its
// cells_w * cells_h rows.
TEST_CASE("analyze -f csv: no cell rows for a frame the decoder does not output", "[cli][analyze][fast]") {
  CHECK(csv_lines(grid_record(false, 0)) == 1);
  CHECK(csv_lines(grid_record(true, 0)) == 1 + 4);
  CHECK(csv_lines(grid_record(false, 2)) == 1 + 4);
}
