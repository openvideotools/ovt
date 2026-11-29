// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.504: `ovt syntax` (chapter 12 §12.2.3) with --trace (§12.2.3.1), run in-process through
// ovt::cli::run() over the committed encoder-made seeds of the index_builder fuzz target (no corpus media is
// committed). A seed is the stream with one selector byte in front.

#include <unistd.h>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "app.h"
#include "completions.h"

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;
using nlohmann::json;

constexpr const char* kHevc = "seed_s_h265_main_bframes.bin";
constexpr const char* kAvc = "seed_s_h264_baseline.bin";
constexpr const char* kAv1 = "seed_s_av1_aom_420.bin";

// A seed written without its selector byte to a temporary file with the extension the sniffer expects.
struct Stream {
  fs::path path;
  Stream(const char* seed, const char* ext) {
    std::ifstream in(fs::path(OVT_CLI_TEST_SEEDS_DIR) / seed, std::ios::binary);
    REQUIRE(in.good());
    Bytes b{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    REQUIRE(b.size() > 1);
    write(Bytes(b.begin() + 1, b.end()), ext);
  }
  Stream(const Bytes& bytes, const char* ext) { write(bytes, ext); }
  Stream(const Stream&) = delete;
  Stream& operator=(const Stream&) = delete;
  Stream(Stream&&) = delete;
  Stream& operator=(Stream&&) = delete;
  ~Stream() {
    std::error_code ec;
    fs::remove_all(path.parent_path(), ec);
  }
  [[nodiscard]] Bytes bytes() const {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

 private:
  void write(const Bytes& bytes, const char* ext) {
    static int n = 0;
    path = fs::temp_directory_path() / ("ovt_syntax_" + std::to_string(::getpid()) + "_" + std::to_string(n++));
    fs::create_directories(path);
    path /= std::string("s.") + ext;
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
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

Result syntax(const Stream& s, std::vector<std::string> extra) {
  std::vector<std::string> args = {"syntax", s.path.string()};
  args.insert(args.end(), extra.begin(), extra.end());
  return invoke(args);
}

json syntax_json(const Stream& s, std::vector<std::string> extra) {
  extra.insert(extra.end(), {"-f", "json"});
  const Result r = syntax(s, extra);
  INFO(r.err);
  REQUIRE(r.code == 0);
  return json::parse(r.out);
}

std::vector<std::string> lines(const std::string& text) {
  std::vector<std::string> out;
  std::istringstream in(text);
  for (std::string l; std::getline(in, l);) {
    out.push_back(l);
  }
  return out;
}

std::size_t unit_count(const Stream& s) {
  return syntax_json(s, {"--list"}).at("result").at("units").size();
}

}  // namespace

TEST_CASE("syntax AT1: --type SPS -f json gives the SPS tree with sps_video_parameter_set_id", "[cli][syntax][fast]") {
  const Stream s(kHevc, "h265");
  const json env = syntax_json(s, {"--type", "SPS"});
  CHECK(env.at("command") == "syntax");
  const json& units = env.at("result").at("units");
  REQUIRE(units.size() == 1);
  CHECK(units[0].at("type") == 33);
  const json& header = units[0].at("header");
  // SPEC-ASSUMPTION(#825): the root is nal_unit with the children nal_unit_header and seq_parameter_set_rbsp
  // (WI-1.106/WI-1.112), so the element is one level below the header's children.
  std::vector<std::string> names;
  for (const json& c : header.at("children")) {
    names.push_back(c.at("name"));
    for (const json& g : c.value("children", json::array())) {
      names.push_back(g.at("name"));
    }
  }
  CHECK(std::find(names.begin(), names.end(), "seq_parameter_set_rbsp") != names.end());
  CHECK(std::find(names.begin(), names.end(), "sps_video_parameter_set_id") != names.end());
}

TEST_CASE("syntax AT3: every --trace line starts with [ovt]", "[cli][syntax][fast]") {
  for (const auto& [seed, ext] : {std::pair{kHevc, "h265"}, std::pair{kAvc, "h264"}, std::pair{kAv1, "obu"}}) {
    const Stream s(seed, ext);
    const Result r = syntax(s, {"--trace"});
    CAPTURE(seed, r.err);
    REQUIRE(r.code == 0);
    const auto ls = lines(r.out);
    CHECK(ls.size() > 50);
    for (const std::string& l : ls) {
      CHECK(l.rfind("[ovt]", 0) == 0);
    }
  }
}

TEST_CASE("syntax trace: column layout, enum names and unit line", "[cli][syntax][fast]") {
  const Stream s(kHevc, "h265");
  const Result r = syntax(s, {"--trace", "--unit", "2"});
  REQUIRE(r.code == 0);
  const auto ls = lines(r.out);
  REQUIRE(ls.size() > 3);
  CHECK(ls[0] == "[ovt] Unit 2  type 34 (PPS_NUT)  offset 0x0000004C  length 7  temporal_id 0");
  CHECK(ls[1] == "[ovt] ---- NAL unit header ----  (H.265 7.3.1.2)");
  CHECK(std::find(ls.begin(), ls.end(),
                  "[ovt]      1  nal_unit_type                                               100010 = 34 (PPS_NUT)") !=
        ls.end());
  CHECK(std::find(ls.begin(), ls.end(),
                  "[ovt]     31  diff_cu_qp_delta_depth                                         010 = 1") != ls.end());
  CHECK(std::find(ls.begin(), ls.end(), "[ovt] ---- Picture Parameter Set ----  (H.265 7.3.2.3.1)") != ls.end());
}

TEST_CASE("syntax list mode: the default unit list in json and text", "[cli][syntax][fast]") {
  const Stream s(kHevc, "h265");
  const json units = syntax_json(s, {}).at("result").at("units");
  REQUIRE(units.size() == 16);
  CHECK(units[0].count("header") == 0);
  CHECK(units[0].at("type_name") == "VPS_NUT");
  CHECK(units[0].at("file_span") == json{{"offset", 4}, {"length", 24}});
  CHECK(units[0].at("epb_positions") == json{10, 15, 18});
  CHECK(units[5].at("frame") == json{{"decode_index", 1}, {"display_index", 4}});
  const Result text = syntax(s, {"--text"});
  REQUIRE(text.code == 0);
  const auto ls = lines(text.out);
  REQUIRE(ls.size() == units.size() + 1);
  CHECK(ls[0].find("type_name") != std::string::npos);
  CHECK(ls[3].find("PPS_NUT") != std::string::npos);
}

// The unit indices `ovt syntax` selects with `extra`.
std::vector<unsigned> indices(const Stream& s, std::vector<std::string> extra) {
  std::vector<unsigned> out;
  const json env = syntax_json(s, std::move(extra));
  for (const json& u : env.at("result").at("units")) {
    out.push_back(u.at("index"));
  }
  return out;
}

TEST_CASE("syntax selectors: --type aliases, --sei and --parameter-sets", "[cli][syntax][fast]") {
  const Stream s(kHevc, "h265");
  CHECK(indices(s, {"--type", "sps"}) == std::vector<unsigned>{1});
  CHECK(indices(s, {"--type", "33"}) == std::vector<unsigned>{1});
  CHECK(indices(s, {"--type", "SPS_NUT", "--type", "pps"}) == std::vector<unsigned>{1, 2});
  CHECK(indices(s, {"--parameter-sets"}) == std::vector<unsigned>{0, 1, 2});
  CHECK(indices(s, {"--sei"}) == std::vector<unsigned>{3});
  CHECK(indices(s, {"--type", "SEI_PREFIX"}) == std::vector<unsigned>{3});
  const json avc = syntax_json(Stream(kAvc, "h264"), {"--type", "SPS", "--type", "pps"}).at("result");
  REQUIRE(avc.at("units").size() >= 2);
  CHECK(avc.at("units")[0].at("type") == 7);
}

TEST_CASE("syntax selectors: --frame, --order, --unit, --all-units and their intersection", "[cli][syntax][fast]") {
  const Stream s(kHevc, "h265");
  CHECK(indices(s, {"--frame", "4"}) == std::vector<unsigned>{5});                       // display index 4
  CHECK(indices(s, {"--frame", "4", "--order", "decode"}) == std::vector<unsigned>{8});  // decode index 4
  CHECK(indices(s, {"--unit", "5", "--unit", "7"}) == std::vector<unsigned>{5, 7});
  CHECK(indices(s, {"--all-units"}).size() == unit_count(s));
  CHECK(indices(s, {"--frame", "0", "--type", "PPS"}) == std::vector<unsigned>{2});  // different flags intersect
  // One --unit alone: the result is that unit's SyntaxNode.
  const json one = syntax_json(s, {"--unit", "2"}).at("result");
  CHECK(one.at("name") == "nal_unit");
  CHECK(one.count("units") == 0);
}

TEST_CASE("syntax usage errors", "[cli][syntax][fast]") {
  const Stream s(kHevc, "h265");
  Result r = syntax(s, {"--unit", "99"});
  CHECK(r.code == 2);
  CHECK(r.err.find("CLI-0003") != std::string::npos);
  r = syntax(s, {"--list", "--unit", "1"});
  CHECK(r.code == 2);
  CHECK(r.err.find("CLI-0006") != std::string::npos);
  r = syntax(s, {"--trace", "-f", "json"});
  CHECK(r.code == 2);
  CHECK(r.err.find("CLI-0006") != std::string::npos);
  r = syntax(s, {"--order", "sideways"});
  CHECK(r.code == 2);
  r = syntax(s, {"-f", "csv"});  // csv and fb arrive with WI-1.504c
  CHECK(r.code == 2);
  CHECK(r.err.find("CLI-0002") != std::string::npos);
  r = invoke({"syntax", "/nonexistent/x.h265"});
  CHECK(r.code == 3);
  CHECK(r.err.find("CLI-0009") != std::string::npos);
}

TEST_CASE("syntax --depth and the text tree", "[cli][syntax][fast]") {
  const Stream s(kHevc, "h265");
  const json shallow = syntax_json(s, {"--unit", "2", "--depth", "1"}).at("result");
  REQUIRE(!shallow.at("children").empty());
  for (const json& c : shallow.at("children")) {
    CHECK(c.count("children") == 0);
  }
  const Result text = syntax(s, {"--unit", "2", "--text"});
  REQUIRE(text.code == 0);
  const auto ls = lines(text.out);
  CHECK(std::find(ls.begin(), ls.end(), "      pps_pic_parameter_set_id = 0 (ue(v)) @16+1") != ls.end());
  CHECK(std::find(ls.begin(), ls.end(), "      nal_unit_type = 34 (u(6)) [PPS_NUT] @1+6") != ls.end());
}

TEST_CASE("syntax --trace prints the diagnostics of a damaged unit", "[cli][syntax][fast]") {
  Bytes cut = Stream(kHevc, "h265").bytes();
  cut.resize(50);  // inside the SPS
  const Stream t(cut, "h265");
  const Result trace = syntax(t, {"--trace", "--unit", "1"});
  REQUIRE(trace.code == 0);
  CHECK(trace.out.find("[ovt] !! ERROR BR-0001 ") != std::string::npos);
  for (const std::string& l : lines(trace.out)) {
    CHECK(l.rfind("[ovt]", 0) == 0);
  }
}

TEST_CASE("syntax determinism", "[cli][syntax][fast]") {
  const Stream s(kAv1, "obu");
  const Result a = syntax(s, {"--all-units", "-f", "json"});
  const Result b = syntax(s, {"--all-units", "-f", "json"});
  REQUIRE(a.code == 0);
  CHECK(a.out == b.out);
  const Result ta = syntax(s, {"--trace"});
  REQUIRE(ta.code == 0);
  CHECK(ta.out == syntax(s, {"--trace"}).out);
}
