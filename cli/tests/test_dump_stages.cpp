// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.521c: `ovt analyze --planes` and `ovt dump --stage` / `--order decode` through the analysis path (chapter 12
// §12.2.6, §12.2.8, #1189, #1199, #1289), run in-process through ovt::cli::run() over the plane-emitting H.264 mock
// plugin "mockplanes" of core/tests/analysis/mock_plugin (Reconstruction and Prediction planes) and the B-pyramid seed
// of the index_builder fuzz target: display 0 1 2 3 4 5 = decode 0 3 2 4 1 6 (every frame of it is shown). The AV1
// hidden-frame form of AT1's second half needs ovt-plugin-aom and a stream with hidden frames (the golden suite's);
// here the mock proves one picture per decode index, written in decode order.

#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "app.h"
#include "completions.h"
#include "test_env.hpp"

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

struct Work {
  fs::path dir;
  std::string file;
  Work() {
    static int n = 0;
    dir = fs::temp_directory_path() / ("ovt_dump_stages_" + std::to_string(::getpid()) + "_" + std::to_string(n++));
    fs::create_directories(dir);
    file = at("bpyramid.h264");
    const std::string b = read_all(fs::path(OVT_CLI_TEST_SEEDS_DIR) / "seed_s_h264_high_bpyramid.bin");
    REQUIRE(b.size() > 1);
    std::ofstream f(file, std::ios::binary);
    f.write(std::next(b.data()), static_cast<std::streamsize>(b.size() - 1));
  }
  Work(const Work&) = delete;
  Work& operator=(const Work&) = delete;
  Work(Work&&) = delete;
  Work& operator=(Work&&) = delete;
  ~Work() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  [[nodiscard]] std::string at(const std::string& name) const { return (dir / name).string(); }
};

struct Result {
  int code = -1;
  std::string out;
  std::string err;
};

// `ovt --no-cache --plugin-dir <planes> <command> <file> <args>`.
Result run_ovt(const Work& w, const std::string& command, const std::vector<std::string>& args) {
  std::FILE* out = std::tmpfile();
  std::FILE* err = std::tmpfile();
  REQUIRE((out != nullptr && err != nullptr));
  ovt::cli::Context ctx;
  ctx.out = out;
  ctx.err = err;
  ctx.completions = ovt::cli::embedded_completions();
  ctx.getenv = ovt::cli::testing::isolated_getenv;
  std::vector<std::string> argv = {"--no-cache", "--plugin-dir", std::string(OVT_MOCK_PLUGIN_ROOT) + "/planes", command,
                                   w.file};
  argv.insert(argv.end(), args.begin(), args.end());
  Result r;
  r.code = ovt::cli::run(argv, ctx);
  r.out = slurp(out);
  r.err = slurp(err);
  static_cast<void>(std::fclose(out));
  static_cast<void>(std::fclose(err));
  return r;
}

Result analyze(const Work& w, const std::vector<std::string>& args) {
  std::vector<std::string> a = {"--plugin", "mockplanes"};
  a.insert(a.end(), args.begin(), args.end());
  return run_ovt(w, "analyze", a);
}

Result dump(const Work& w, const std::vector<std::string>& args) {
  std::vector<std::string> a = {"--plugin", "mockplanes"};
  a.insert(a.end(), args.begin(), args.end());
  return run_ovt(w, "dump", a);
}

std::string stem(int decode_index, const std::string& stage, const std::string& plane) {
  std::string index = std::to_string(decode_index);
  index.insert(0, 6 - std::min<std::size_t>(index.size(), 6), '0');
  return index + "_" + stage + "_" + plane;
}

// The `--order` sequence of {decode_index, display_index} of an `analyze -f json` result.
std::vector<std::pair<int, int>> frames_of(const json& result) {
  std::vector<std::pair<int, int>> frames;
  for (const json& fa : result) {
    frames.emplace_back(fa["frame"]["id"]["decode_index"].get<int>(), fa["frame"]["id"].value("display_index", -1));
  }
  return frames;
}

}  // namespace

TEST_CASE("WI-2.521c AT1: dump --stage pred equals the concatenated analyze --planes raw files, frame by frame",
          "[cli][analyze][dump][planes][fast]") {
  const Work w;
  const std::string planes_dir = w.at("analysis.json.planes");
  const Result a = analyze(w, {"--range", "0-5", "--planes", "pred", "-f", "json", "-o", w.at("analysis.json")});
  INFO(a.err);
  REQUIRE(a.code == 0);
  const json doc = json::parse(read_all(w.at("analysis.json")));
  const std::vector<std::pair<int, int>> frames = frames_of(doc["result"]);
  REQUIRE(frames.size() == 6);

  const Result d = dump(
      w, {"--stage", "pred", "--container", "yuv", "--frames", "0-5", "-o", w.at("pred.yuv"), "--md5", "-f", "text"});
  INFO(d.err);
  REQUIRE(d.code == 0);

  std::string expected;
  std::vector<std::string> per_frame;
  for (const auto& [decode, display] : frames) {
    std::string frame;
    for (const char* plane : {"y", "u", "v"}) {
      frame += read_all(fs::path(planes_dir) / (stem(decode, "pred", plane) + ".raw"));
    }
    per_frame.push_back(frame);
    expected += frame;
  }
  CHECK(read_all(w.at("pred.yuv")) == expected);
  CHECK(read_all(w.at("pred.yuv.md5")).find("sequence,") != std::string::npos);
}

TEST_CASE("WI-2.521c: analyze --planes writes one raw file and one sidecar per frame, stage and plane",
          "[cli][analyze][planes][fast]") {
  const Work w;
  const Result a = analyze(w, {"--frame", "1", "--planes", "recon,pred", "--planes-dir", w.at("planes"), "-f", "json"});
  INFO(a.err);
  REQUIRE(a.code == 0);
  const json record = json::parse(a.out)["result"][0];
  const int decode = record["frame"]["id"]["decode_index"].get<int>();
  const int display = record["frame"]["id"]["display_index"].get<int>();
  REQUIRE(record["planes"].size() == 6);
  std::vector<std::string> names;
  for (const json& p : record["planes"]) {
    names.push_back(p["blob_id"].get<std::string>());
  }
  for (const char* stage : {"recon", "pred"}) {
    for (const char* plane : {"y", "u", "v"}) {
      const std::string raw = stem(decode, stage, plane) + ".raw";
      CHECK(std::find(names.begin(), names.end(), raw) != names.end());  // the blob id is the file name only
      REQUIRE(fs::exists(fs::path(w.at("planes")) / raw));
      const json side = json::parse(read_all(fs::path(w.at("planes")) / (stem(decode, stage, plane) + ".json")));
      CHECK(side["decode_index"] == decode);
      CHECK(side["display_index"] == display);
      CHECK(side["stage"] == stage);
      CHECK(side["plane"] == plane);
      CHECK(side["bit_depth"] == 8);
      CHECK(side["sample_bytes"] == 1);
      CHECK(side["signed"] == false);
      CHECK(side["chroma_format"] == 1);
      CHECK(fs::file_size(fs::path(w.at("planes")) / raw) ==
            static_cast<std::uintmax_t>(side["width"].get<int>()) *
                static_cast<std::uintmax_t>(side["height"].get<int>()));  // tightly packed
    }
  }
}

TEST_CASE("WI-2.521c: analyze --planes is deterministic and its option errors are CLI-0001 and CLI-0006",
          "[cli][analyze][planes][fast]") {
  const Work w;
  REQUIRE(analyze(w, {"--frame", "0", "--planes", "pred", "--planes-dir", w.at("one"), "-f", "json"}).code == 0);
  REQUIRE(analyze(w, {"--frame", "0", "--planes", "pred", "--planes-dir", w.at("two"), "-f", "json"}).code == 0);
  const std::string name = stem(0, "pred", "y") + ".raw";
  CHECK(read_all(fs::path(w.at("one")) / name) == read_all(fs::path(w.at("two")) / name));

  const Result none = analyze(w, {"--frame", "0", "--planes", "pred"});
  CHECK(none.code == 2);
  CHECK(none.err.find("CLI-0006") != std::string::npos);
  CHECK(none.err.find("option --planes needs -o or --planes-dir") != std::string::npos);
  const Result bad = analyze(w, {"--frame", "0", "--planes", "nope", "--planes-dir", w.at("x")});
  CHECK(bad.code == 2);
  CHECK(bad.err.find("CLI-0001") != std::string::npos);
  const Result off = analyze(w, {"--frame", "0", "--planes", "none", "-f", "json"});  // none is the default: no files
  CHECK(off.code == 0);
  const Result noop = analyze(w, {"--frame", "0", "--planes", "none", "--planes-dir", w.at("y")});
  CHECK(noop.code == 2);
}

TEST_CASE("WI-2.521c: an unwritable --planes-dir is CLI-0004, exit 3", "[cli][analyze][planes][fast]") {
  const Work w;
  {
    std::ofstream(w.at("blocker")) << "x";
  }
  const Result r = analyze(w, {"--frame", "0", "--planes", "pred", "--planes-dir", w.at("blocker/sub"), "-f", "json"});
  CHECK(r.code == 3);
  CHECK(r.out.find("CLI-0004") != std::string::npos);
}

TEST_CASE(
    "WI-2.521c AT1: dump --order decode --stage recon --plugin writes one picture per decode index, in decode order",
    "[cli][dump][planes][fast]") {
  const Work w;
  const Result a =
      analyze(w, {"--all", "--order", "decode", "--planes", "recon", "--planes-dir", w.at("rec"), "-f", "json"});
  INFO(a.err);
  REQUIRE(a.code == 0);
  const std::vector<std::pair<int, int>> frames = frames_of(json::parse(a.out)["result"]);
  const std::size_t decoded = frames.size();
  REQUIRE(decoded > 6);

  const Result d = dump(w, {"--order", "decode", "--stage", "recon", "--container", "yuv", "--frames", "all", "-o",
                            w.at("decode.yuv"), "--md5", "-f", "json"});
  INFO(d.err);
  REQUIRE(d.code == 0);
  const json manifest = json::parse(d.out);
  CHECK(manifest["result"]["order"] == "decode");
  CHECK(manifest["result"]["outputs"][0]["frames_written"] == decoded);
  CHECK(manifest["result"]["decoder_id"] == "mockplanes");
  std::string expected;
  for (const auto& [decode, display] : frames) {
    for (const char* plane : {"y", "u", "v"}) {
      expected += read_all(fs::path(w.at("rec")) / (stem(decode, "recon", plane) + ".raw"));
    }
  }
  CHECK(read_all(w.at("decode.yuv")) == expected);
  const auto& md5 = manifest["result"]["outputs"][0]["md5"];
  REQUIRE(md5.size() == decoded);
  CHECK(md5[2]["frame"]["decode_index"] == 2);  // output order is decode order
}

TEST_CASE("WI-2.521c: dump --order decode on the playback path is CLI-0006", "[cli][dump][planes][fast]") {
  const Work w;
  const Result r = run_ovt(w, "dump", {"--order", "decode", "--md5"});
  CHECK(r.code == 2);
  CHECK(r.err.find("CLI-0006") != std::string::npos);
  CHECK(r.err.find("options --order decode and --sw/--hw playback are mutually exclusive") != std::string::npos);
}

TEST_CASE("WI-2.521c: several stages need {stage} in -o and each gets its own file", "[cli][dump][planes][fast]") {
  const Work w;
  const Result bad =
      dump(w, {"--stage", "recon", "--stage", "pred", "--container", "yuv", "--frames", "0-0", "-o", w.at("both.yuv")});
  CHECK(bad.code == 2);
  CHECK(bad.err.find("{stage}") != std::string::npos);
  const Result ok = dump(w, {"--stage", "recon", "--stage", "pred", "--container", "yuv", "--frames", "0-0", "-o",
                             w.at("{stage}.yuv"), "-f", "json"});
  INFO(ok.err);
  REQUIRE(ok.code == 0);
  const json outputs = json::parse(ok.out)["result"]["outputs"];
  REQUIRE(outputs.size() == 2);
  CHECK(outputs[0]["stage"] == "Reconstruction");
  CHECK(outputs[1]["stage"] == "Prediction");
  CHECK(fs::exists(w.at("recon.yuv")));
  CHECK(fs::exists(w.at("pred.yuv")));
  CHECK(read_all(w.at("recon.yuv")) != read_all(w.at("pred.yuv")));  // the mock's stage term differs
}

TEST_CASE("WI-2.521c: a stage the plugin does not export is CLI-0012 at Error severity, exit 4",
          "[cli][dump][planes][fast]") {
  const Work w;
  const Result r = dump(w, {"--stage", "residual", "--container", "yuv", "-o", w.at("r.yuv"), "--frames", "0-0"});
  CHECK(r.code == 4);
  CHECK(r.err.find("CLI-0012") != std::string::npos);
  CHECK(r.err.find("stage residual is not available") != std::string::npos);
  CHECK_FALSE(fs::exists(w.at("r.yuv")));
  const Result y4m = dump(w, {"--stage", "residual", "-o", w.at("r.y4m"), "--frames", "0-0"});
  CHECK(y4m.code == 2);  // the signed stages are not video
}

TEST_CASE("WI-2.521c: dump --stage with a Y4M container writes the header and a FRAME", "[cli][dump][planes][fast]") {
  const Work w;
  // One frame: the mock's picture size varies from frame to frame, which ends a Y4M dump (CLI-0009, exit 4).
  const Result r = dump(w, {"--stage", "pred", "--y4m", "--frames", "0-0", "-o", w.at("p.y4m")});
  INFO(r.err << r.out);
  REQUIRE(r.code == 0);
  const std::string y4m = read_all(w.at("p.y4m"));
  CHECK(y4m.starts_with("YUV4MPEG2 "));
  std::size_t frames = 0;
  for (std::size_t at = y4m.find("FRAME\n"); at != std::string::npos; at = y4m.find("FRAME\n", at + 1)) {
    ++frames;
  }
  CHECK(frames == 1);
}
