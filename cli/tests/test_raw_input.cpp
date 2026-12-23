// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.516b (FR-CLI-012, chapter 12 §12.1.5): `--raw-format`, `--input-format raw` and `--raw-candidates` for a
// headerless YUV file and for stdin, run in-process through ovt::cli::run().

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "app.h"
#include "completions.h"

namespace {

namespace fs = std::filesystem;
using nlohmann::json;

struct Result {
  int code = -1;
  std::string out;
  std::string err;
};

std::string slurp(std::FILE* f) {
  std::string s;
  std::rewind(f);
  for (int c = std::fgetc(f); c != EOF; c = std::fgetc(f)) {
    s.push_back(static_cast<char>(c));
  }
  return s;
}

struct Raw {
  fs::path dir;
  fs::path file;
  std::string bytes;
  Raw() {
    static int n = 0;
    dir = fs::temp_directory_path() / ("ovt_raw_input_" + std::to_string(n++));
    fs::create_directories(dir);
    file = dir / "raw64.yuv";
    for (int i = 0; i < 64 * 64 * 3 / 2 * 3; ++i) {  // three 64x64 yuv420p frames
      bytes.push_back(static_cast<char>((i * 7) % 256));
    }
    std::ofstream(file, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  }
  Raw(const Raw&) = delete;
  Raw& operator=(const Raw&) = delete;
  Raw(Raw&&) = delete;
  Raw& operator=(Raw&&) = delete;
  ~Raw() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

Result run_ovt(const Raw& raw, const std::vector<std::string>& args, bool from_stdin) {
  std::FILE* in = std::tmpfile();
  std::FILE* out = std::tmpfile();
  std::FILE* err = std::tmpfile();
  REQUIRE((in != nullptr && out != nullptr && err != nullptr));
  REQUIRE(std::fwrite(raw.bytes.data(), 1, raw.bytes.size(), in) == raw.bytes.size());
  std::rewind(in);
  ovt::cli::Context ctx;
  ctx.in = in;
  ctx.out = out;
  ctx.err = err;
  ctx.completions = ovt::cli::embedded_completions();
  ctx.getenv = [](const std::string&) -> std::optional<std::string> { return std::nullopt; };
  std::vector<std::string> argv = {"--cache-dir", (raw.dir / "cache").string(), "--no-cache"};
  argv.insert(argv.end(), args.begin(), args.end());
  argv.insert(argv.begin() + 3 + 1, from_stdin ? std::string("-") : raw.file.string());
  Result r;
  r.code = ovt::cli::run(argv, ctx);
  r.out = slurp(out);
  r.err = slurp(err);
  static_cast<void>(std::fclose(in));
  static_cast<void>(std::fclose(out));
  static_cast<void>(std::fclose(err));
  return r;
}

json normalised(const Result& r) {
  INFO(r.err);
  json doc = json::parse(r.out);
  doc["input"]["path"] = "<input>";
  doc["input"]["source_hash"] = "<hash>";
  return doc;
}

}  // namespace

TEST_CASE("raw input: stdin with --raw-format equals the file by path (AT1)", "[cli][raw][stdin][fast]") {
  const Raw raw;
  for (const char* command : {"probe", "info"}) {
    CAPTURE(command);
    const std::vector<std::string> args = {command, "--raw-format", "64x64:yuv420p", "-f", "json"};
    const Result piped = run_ovt(raw, args, true);
    const Result by_path = run_ovt(raw, args, false);
    REQUIRE(by_path.code == 0);
    CHECK(piped.code == 0);
    CHECK(json::parse(piped.out)["input"]["path"] == "-");
    CHECK(normalised(piped) == normalised(by_path));
    CHECK(json::parse(piped.out)["result"]["format"] == "raw");
  }
  // Nothing is left in the cache folder.
  std::error_code ec;
  CHECK((!fs::exists(raw.dir / "cache" / "spool") || fs::is_empty(raw.dir / "cache" / "spool")));
}

TEST_CASE("raw input: --input-format raw takes the geometry from --raw-format", "[cli][raw][fast]") {
  const Raw raw;
  const Result a =
      run_ovt(raw, {"probe", "--input-format", "raw", "--raw-format", "64x64:yuv420p", "-f", "json"}, false);
  const Result b = run_ovt(raw, {"probe", "--raw-format", "64x64:yuv420p", "-f", "json"}, false);
  CHECK(a.code == 0);
  CHECK(normalised(a) == normalised(b));
}

TEST_CASE("raw input: --raw-candidates is CNT-RAW-0002 and exit 4 (AT2)", "[cli][raw][fast]") {
  const Raw raw;
  const Result r = run_ovt(raw, {"probe", "--raw-candidates", "-f", "json"}, false);
  CHECK(r.code == 4);
  // A failed open writes the diagnostic to stderr, one JSON line (§12.1.4).
  const json diag = json::parse(r.err.substr(0, r.err.find('\n')));
  CHECK(diag["code"] == "CNT-RAW-0002");
}

TEST_CASE("raw input: a malformed geometry is CLI-0001, exit 2", "[cli][raw][fast]") {
  const Raw raw;
  for (const char* bad : {"64x64", "yuv420p", "64:yuv420p", "64x64:yuv420p:", "axb:yuv420p"}) {
    CAPTURE(bad);
    const Result r = run_ovt(raw, {"probe", "--raw-format", bad}, false);
    CHECK(r.code == 2);
    CHECK(r.err.find("CLI-0001") != std::string::npos);
  }
}

TEST_CASE("raw input: an unknown pix_fmt is an input error, not a crash", "[cli][raw][fast]") {
  const Raw raw;
  const Result r = run_ovt(raw, {"probe", "--raw-format", "64x64:nosuchfmt", "-f", "json"}, false);
  CHECK(r.code != 0);
}
