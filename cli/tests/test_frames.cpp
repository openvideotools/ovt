// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.506: `ovt frames` (chapter 12 §12.2.5), run in-process through ovt::cli::run() over the committed encoder-made
// seeds of the index_builder fuzz target (a seed is the stream with one selector byte in front). The golden CSVs in
// cli/tests/golden/frames/ are the decode-order table with --refs --stats of three seeds, written by this command and
// checked for the columns by the tests below (not by an outside tool: no other program lists FrameInfo).

#include <unistd.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "app.h"
#include "completions.h"

namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using Table = std::vector<std::map<std::string, std::string>>;

constexpr const char* kHevc = "h265_main_bframes";
constexpr const char* kAvc = "h264_baseline";
constexpr const char* kAv1 = "av1_aom_420";  // hidden frames (altref) in decode order

std::string read_all(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A scratch directory holding the stream of one seed.
struct Scratch {
  fs::path dir;
  fs::path file;
  explicit Scratch(const char* seed) {
    static int n = 0;
    dir = fs::temp_directory_path() / ("ovt_frames_" + std::to_string(::getpid()) + "_" + std::to_string(n++));
    fs::create_directories(dir);
    file = dir / "s.bin";
    const std::string b = read_all(fs::path(OVT_CLI_TEST_SEEDS_DIR) / (std::string("seed_s_") + seed + ".bin"));
    REQUIRE(b.size() > 1);
    std::ofstream f(file, std::ios::binary);
    f.write(std::next(b.data()), static_cast<std::streamsize>(b.size() - 1));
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
  r.code = ovt::cli::run(args, ctx);
  r.out = slurp(out);
  r.err = slurp(err);
  static_cast<void>(std::fclose(out));
  static_cast<void>(std::fclose(err));
  return r;
}

Result frames(const Scratch& s, std::vector<std::string> extra) {
  std::vector<std::string> args = {"frames", s.file.string(), "--no-cache"};
  args.insert(args.end(), extra.begin(), extra.end());
  return invoke(args);
}

std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> v;
  std::size_t pos = 0;
  while (true) {
    const std::size_t next = s.find(sep, pos);
    v.push_back(s.substr(pos, next == std::string::npos ? std::string::npos : next - pos));
    if (next == std::string::npos) {
      return v;
    }
    pos = next + 1;
  }
}

// A CSV without quoted fields (every column of §12.2.5 is a number, a name or a `|` list).
Table parse_csv(const std::string& text, std::string* header = nullptr) {
  REQUIRE((!text.empty() && text.back() == '\n'));
  const std::vector<std::string> lines = split(text.substr(0, text.size() - 1), '\n');
  REQUIRE(!lines.empty());
  if (header != nullptr) {
    *header = lines[0];
  }
  const std::vector<std::string> names = split(lines[0], ',');
  Table t;
  for (std::size_t i = 1; i < lines.size(); ++i) {
    const std::vector<std::string> cells = split(lines[i], ',');
    REQUIRE(cells.size() == names.size());
    std::map<std::string, std::string> row;
    for (std::size_t c = 0; c < names.size(); ++c) {
      row[names[c]] = cells[c];
    }
    t.push_back(row);
  }
  return t;
}

constexpr const char* kBase =
    "display_index,decode_index,type,shown,is_rap,structure,temporal_id,layer_id,poc,pts,dts,time_s,size_bytes,unit_"
    "count,qp_base,coded_w,coded_h,crop_w,crop_h,bit_depth,chroma_format,first_unit_offset";

}  // namespace

TEST_CASE("frames AT1: hidden AV1 frames have display_index -1 and are listed only with --order decode",
          "[cli][frames][fast]") {
  const Scratch s(kAv1);
  std::string header;
  const Table decode = parse_csv(frames(s, {"--order", "decode", "-f", "csv"}).out, &header);
  CHECK(header == kBase);
  std::size_t hidden = 0;
  std::size_t shown = 0;
  for (const auto& row : decode) {
    if (row.at("shown") == "0") {
      ++hidden;
      CHECK(row.at("display_index") == "-1");
    } else {
      ++shown;
      CHECK(row.at("display_index") != "-1");
    }
  }
  CHECK(hidden > 0);
  const Result display = frames(s, {"-f", "csv"});
  REQUIRE(display.code == 0);
  const Table by_display = parse_csv(display.out);
  CHECK(by_display.size() == shown);
  for (std::size_t i = 0; i < by_display.size(); ++i) {
    CHECK(by_display[i].at("display_index") == std::to_string(i));
    CHECK(by_display[i].at("shown") == "1");
  }
  // Decode order is stable: decode_index counts 0..n-1.
  for (std::size_t i = 0; i < decode.size(); ++i) {
    CHECK(decode[i].at("decode_index") == std::to_string(i));
  }
}

TEST_CASE("frames AT2: --columns type,size_bytes gives exactly that header", "[cli][frames][fast]") {
  const Scratch s(kHevc);
  const Result r = frames(s, {"--columns", "type,size_bytes", "-f", "csv"});
  REQUIRE(r.code == 0);
  CHECK(r.out.substr(0, r.out.find('\n')) == "type,size_bytes");
  const Result order = frames(s, {"--columns", "size_bytes,display_index", "-f", "csv"});
  CHECK(order.out.substr(0, order.out.find('\n')) == "size_bytes,display_index");
  CHECK(r.out.find("decode_index") == std::string::npos);
}

TEST_CASE("frames: golden decode-order tables with --refs --stats", "[cli][frames][fast][golden]") {
  for (const char* seed : {kAv1, kHevc, kAvc}) {
    const Scratch s(seed);
    const Result r = frames(s, {"--order", "decode", "--refs", "--stats", "-f", "csv"});
    INFO(seed << ": " << r.err);
    REQUIRE(r.code == 0);
    CHECK(r.out == read_all(fs::path(OVT_CLI_TEST_GOLDEN_DIR) / "frames" / (std::string(seed) + ".decode.csv")));
    // Determinism (§0.7.5): the same bytes twice.
    CHECK(frames(s, {"--order", "decode", "--refs", "--stats", "-f", "csv"}).out == r.out);
  }
}

TEST_CASE("frames: --refs and --stats columns follow the base ones", "[cli][frames][fast]") {
  const Scratch s(kHevc);
  std::string header;
  const Table t = parse_csv(frames(s, {"--order", "decode", "--refs", "--stats", "-f", "csv"}).out, &header);
  CHECK(header == std::string(kBase) + ",declared_refs,dpb_after,cum_bytes,bitrate_window_bps");
  REQUIRE(!t.empty());
  // cum_bytes: running sum in decode order, whatever --order and --frames say (#1212).
  std::uint64_t sum = 0;
  for (const auto& row : t) {
    sum += std::stoull(row.at("size_bytes"));
    CHECK(row.at("cum_bytes") == std::to_string(sum));
  }
  const Table display = parse_csv(frames(s, {"--stats", "--frames", "2-4", "-f", "csv"}).out);
  REQUIRE(display.size() == 3);
  for (const auto& row : display) {
    CHECK(row.at("cum_bytes") == t[std::stoul(row.at("decode_index"))].at("cum_bytes"));
  }
  // bitrate_window_bps: 8 * bytes of the frames with pts in (pts - 1 s, pts]; the seed runs 25 fps.
  for (const auto& row : t) {
    const long pts = std::stol(row.at("pts"));
    std::uint64_t bytes = 0;
    for (const auto& other : t) {
      const long p = std::stol(other.at("pts"));
      if (p <= pts && (pts - p) * 1 < 25) {
        bytes += std::stoull(other.at("size_bytes"));
      }
    }
    CHECK(row.at("bitrate_window_bps") == std::to_string(bytes * 8));
  }
  // --refs joins decode indices with '|'.
  CHECK(std::any_of(t.begin(), t.end(),
                    [](const auto& r) { return r.at("declared_refs").find('|') != std::string::npos; }));
}

TEST_CASE("frames: --frames selects positions of the output order", "[cli][frames][fast]") {
  const Scratch s(kHevc);
  const Table all = parse_csv(frames(s, {"-f", "csv"}).out);
  const Table some = parse_csv(frames(s, {"--frames", "1-3", "--frames", "5", "-f", "csv"}).out);
  REQUIRE(some.size() == 4);
  CHECK(some[0].at("display_index") == "1");
  CHECK(some[3].at("display_index") == "5");
  const Table raps = parse_csv(frames(s, {"--frames", "rap", "-f", "csv"}).out);
  REQUIRE(!raps.empty());
  for (const auto& row : raps) {
    CHECK(row.at("is_rap") == "1");
  }
  CHECK(raps.size() < all.size());
  const Table decode = parse_csv(frames(s, {"--order", "decode", "--frames", "2", "-f", "csv"}).out);
  REQUIRE(decode.size() == 1);
  CHECK(decode[0].at("decode_index") == "2");
  const Result past = frames(s, {"--frames", "9999", "-f", "csv"});
  CHECK(past.code == 2);
  CHECK(past.err.find("CLI-0003") != std::string::npos);
}

TEST_CASE("frames: usage errors", "[cli][frames][fast]") {
  const Scratch s(kHevc);
  const Result unknown = frames(s, {"--columns", "type,nope", "-f", "csv"});
  CHECK(unknown.code == 2);
  CHECK(unknown.err.find("CLI-0001") != std::string::npos);
  CHECK(unknown.err.find("nope") != std::string::npos);
  for (const char* fmt : {"json", "fb"}) {
    const Result cols = frames(s, {"--columns", "type", "-f", fmt, "-o", (s.dir / "o").string()});
    CHECK(cols.code == 2);
    CHECK(cols.err.find("CLI-0006") != std::string::npos);
    const Result stats = frames(s, {"--stats", "-f", fmt, "-o", (s.dir / "o").string()});
    CHECK(stats.code == 2);
    CHECK(stats.err.find("CLI-0006") != std::string::npos);
  }
  const Result yuview = frames(s, {"-f", "yuview"});
  CHECK(yuview.code == 2);
  CHECK(yuview.err.find("CLI-0002") != std::string::npos);
}

TEST_CASE("frames: json carries FrameInfo records; --refs governs declared_refs and dpb_after", "[cli][frames][fast]") {
  const Scratch s(kAv1);
  const json plain = json::parse(frames(s, {"--order", "decode", "-f", "json"}).out);
  const json& result = plain.at("result");
  REQUIRE(result.is_array());
  const Table csv = parse_csv(frames(s, {"--order", "decode", "-f", "csv"}).out);
  REQUIRE(result.size() == csv.size());
  for (std::size_t i = 0; i < csv.size(); ++i) {
    CHECK(result[i].at("id").at("decode_index").get<int>() == static_cast<int>(i));
    CHECK(result[i].at("shown").get<bool>() == (csv[i].at("shown") == "1"));
    CHECK(std::to_string(result[i].at("size_bytes").get<std::uint64_t>()) == csv[i].at("size_bytes"));
    CHECK_FALSE(result[i].contains("declared_refs"));
    CHECK_FALSE(result[i].contains("dpb_after"));
  }
  const json refs = json::parse(frames(s, {"--order", "decode", "--refs", "-f", "json"}).out);
  CHECK(std::any_of(refs.at("result").begin(), refs.at("result").end(),
                    [](const json& f) { return f.contains("declared_refs") && !f.at("declared_refs").empty(); }));
}

TEST_CASE("frames: fb is the envelope then one OVTF size-prefixed FrameInfo per frame", "[cli][frames][fast]") {
  const Scratch s(kHevc);
  const fs::path out = s.dir / "frames.fb";
  const Result r = frames(s, {"--frames", "0-3", "-f", "fb", "-o", out.string()});
  REQUIRE(r.code == 0);
  const std::string bytes = read_all(out);
  REQUIRE(bytes.size() > 8);
  CHECK(bytes.compare(0, 8, std::string("OVTFBS\x01\x00", 8)) == 0);
  std::size_t pos = 8;
  std::size_t records = 0;
  std::size_t ovtf = 0;
  while (pos + 4 <= bytes.size()) {
    std::uint32_t len = 0;
    std::memcpy(&len, std::next(bytes.data(), static_cast<std::ptrdiff_t>(pos)), sizeof(len));
    REQUIRE(pos + 4 + len <= bytes.size());
    const std::string id = bytes.substr(pos + 4 + 4, 4);
    if (records == 0) {
      CHECK(id == "OVTE");
    } else {
      CHECK(id == "OVTF");
      ++ovtf;
    }
    ++records;
    pos += 4 + len;
  }
  CHECK(pos == bytes.size());
  CHECK(ovtf == 4);
}

TEST_CASE("frames: text prints an aligned table", "[cli][frames][fast]") {
  const Scratch s(kAvc);
  const Result r = frames(s, {"--columns", "display_index,type,size_bytes", "-f", "text"});
  REQUIRE(r.code == 0);
  CHECK(r.out.rfind("display_index  type  size_bytes", 0) == 0);
}

TEST_CASE("frames: frames sharing a pts share one bitrate_window_bps", "[cli][frames][fast]") {
  // The frame-count base (1/1 with SYN-GEN-0104), timed at the assumed 25 fps (#1539): the window of a frame is every
  // pts group in (pts - 25, pts], and frames sharing a pts (hidden frames share their pts) share it.
  const Scratch s(kAv1);
  const Table t = parse_csv(frames(s, {"--order", "decode", "--stats", "-f", "csv"}).out);
  std::map<long, std::uint64_t> group_bytes;
  for (const auto& row : t) {
    group_bytes[std::stol(row.at("pts"))] += std::stoull(row.at("size_bytes"));
  }
  bool tie = false;
  for (const auto& row : t) {
    const long pts = std::stol(row.at("pts"));
    tie = tie || group_bytes.at(pts) > std::stoull(row.at("size_bytes"));
    std::uint64_t window = 0;
    for (const auto& [p, bytes] : group_bytes) {
      if (p <= pts && pts - p < 25) {
        window += bytes;
      }
    }
    CHECK(row.at("bitrate_window_bps") == std::to_string(window * 8));
  }
  CHECK(tie);
}
