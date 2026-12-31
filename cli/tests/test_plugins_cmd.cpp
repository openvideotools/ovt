// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.520: `ovt plugins` (chapter 12 §12.2.14) run in-process through ovt::cli::run() over the mock plugins and the
// fake (abi_version 2) plugin. The plugin host is a process singleton that keeps every directory it was given, so
// each test case runs as its own process under ctest (a whole-binary run sees earlier cases' directories first).
// Acceptance test 1 = "--check with the fake plugin"; acceptance test 2 = "OVT_PLUGIN_PATH set".

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "app.h"
#include "completions.h"

namespace {

using nlohmann::json;

#if defined(__APPLE__)
const std::string kExt = ".dylib";
#else
const std::string kExt = ".so";
#endif

std::string mock_dir(const char* sub) {
  return std::string(OVT_MOCK_PLUGIN_ROOT) + "/" + sub;
}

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

// Runs `ovt <args>` with the process environment (the plugin host reads it too).
Result invoke(const std::vector<std::string>& args) {
  std::FILE* out = std::tmpfile();
  std::FILE* err = std::tmpfile();
  REQUIRE((out != nullptr && err != nullptr));
  ovt::cli::Context ctx;
  ctx.out = out;
  ctx.err = err;
  ctx.completions = ovt::cli::embedded_completions();
  ctx.getenv = [](const std::string& name) -> std::optional<std::string> {
    const char* v = std::getenv(name.c_str());  // NOLINT(concurrency-mt-unsafe): single-threaded test
    return v != nullptr ? std::optional<std::string>(v) : std::nullopt;
  };
  Result r;
  r.code = ovt::cli::run(args, ctx);
  r.out = slurp(out);
  r.err = slurp(err);
  static_cast<void>(std::fclose(out));
  static_cast<void>(std::fclose(err));
  return r;
}

Result invoke_json(const std::vector<std::string>& args, json& doc) {
  Result r = invoke(args);
  doc = json::parse(r.out);
  return r;
}

struct ScopedEnv {
  const char* name;
  ScopedEnv(const char* n, const std::string& value) : name(n) {
    static_cast<void>(setenv(name, value.c_str(), 1));  // NOLINT(concurrency-mt-unsafe)
  }
  ~ScopedEnv() { static_cast<void>(unsetenv(name)); }  // NOLINT(concurrency-mt-unsafe)
  ScopedEnv(const ScopedEnv&) = delete;
  ScopedEnv& operator=(const ScopedEnv&) = delete;
  ScopedEnv(ScopedEnv&&) = delete;
  ScopedEnv& operator=(ScopedEnv&&) = delete;
};

const json* find_plugin(const json& doc, std::string_view id) {
  for (const json& p : doc.at("result").at("plugins")) {
    if (p.at("id") == id) {
      return &p;
    }
  }
  return nullptr;
}

bool has_code(const json& doc, std::string_view code, std::string_view severity) {
  return std::any_of(doc.at("diagnostics").begin(), doc.at("diagnostics").end(),
                     [&](const json& d) { return d.at("code") == code && d.at("severity") == severity; });
}

}  // namespace

// WI-2.520b acceptance test 2 (WI-2.520 acceptance test 3).
TEST_CASE("ovt plugins -f json with OVT_PLUGIN_PATH set lists its entries first in search_paths",
          "[cli][plugins][fast]") {
  const std::string first = mock_dir("mock");
  const std::string second = mock_dir("hevc");
  const ScopedEnv env("OVT_PLUGIN_PATH", first + ":" + second);
  json doc;
  CHECK(invoke_json({"plugins", "-f", "json"}, doc).code == 0);
  CHECK(doc.at("command") == "plugins");
  CHECK(doc.at("status") == "OK");
  const json& paths = doc.at("result").at("search_paths");
  REQUIRE(paths.size() == 2);  // no trailing ':' in the variable: the platform defaults are replaced
  CHECK(paths[0] == first);
  CHECK(paths[1] == second);
  const json* mock = find_plugin(doc, "mock");
  REQUIRE(mock != nullptr);
  CHECK(mock->at("kind") == "analysis");
  CHECK(mock->at("codec") == "H264");
  CHECK(mock->at("abi_version") == 1);
  CHECK(mock->at("path") == first + "/libovt_plugin_mock" + kExt);
  CHECK_FALSE(mock->contains("sha256"));  // verbose only
  CHECK_FALSE(mock->contains("notes"));
  REQUIRE(find_plugin(doc, "mockhevc") != nullptr);
  CHECK(find_plugin(doc, "mockhevc")->at("codec") == "H265");
}

// WI-2.520b acceptance test 1 (WI-2.520 acceptance test 2).
TEST_CASE("ovt plugins --check with the fake plugin in --plugin-dir exits 6 with ANA-PLG-0001",
          "[cli][plugins][fast]") {
  const std::string fake = OVT_FAKE_PLUGIN_DIR;
  json doc;
  CHECK(invoke_json({"plugins", "--check", "--plugin-dir", fake, "-f", "json"}, doc).code == 6);
  CHECK(doc.at("status") == "PLUGIN");
  CHECK(has_code(doc, "ANA-PLG-0001", "Error"));
  bool names_file = false;
  for (const json& d : doc.at("diagnostics")) {
    const std::string msg = d.at("message");
    names_file =
        names_file || (d.at("code") == "ANA-PLG-0001" && msg.find("libovt_plugin_fake" + kExt) != std::string::npos &&
                       msg.find("abi_version 2, host expects 1") != std::string::npos);
  }
  CHECK(names_file);
  CHECK(doc.at("result").at("search_paths")[0] == fake);  // --plugin-dir comes first
  CHECK(find_plugin(doc, "fake") == nullptr);
  // The text format prints the diagnostic on stderr and still exits 6.
  const Result t = invoke({"plugins", "--check", "--plugin-dir", fake, "-f", "text"});
  CHECK(t.code == 6);
  CHECK(t.err.find("ANA-PLG-0001") != std::string::npos);
}

// WI-2.520b acceptance test 3.
TEST_CASE("ovt plugins --plugin-dir replaces OVT_PLUGIN_PATH and the platform defaults follow",
          "[cli][plugins][fast]") {
  const ScopedEnv env("OVT_PLUGIN_PATH", mock_dir("hevc"));
  const std::string dir = mock_dir("av1");
  json doc;
  REQUIRE(invoke_json({"plugins", "--plugin-dir", dir, "-f", "json"}, doc).code == 0);
  const json& paths = doc.at("result").at("search_paths");
  REQUIRE(!paths.empty());
  CHECK(paths[0] == dir);
  CHECK(std::find(paths.begin(), paths.end(), json(mock_dir("hevc"))) == paths.end());
  CHECK(find_plugin(doc, "mockav1") != nullptr);
  CHECK(find_plugin(doc, "mockhevc") == nullptr);
}

// WI-3.318 acceptance test 1: the example metric plugin (plugins/ovt-metric-example, built out of tree) sits in a
// plugin directory and `ovt plugins --metrics` lists it; nothing about libovt-core is rebuilt for it.
TEST_CASE("ovt plugins --metrics lists the out-of-tree example plugin msad", "[cli][plugins][fast]") {
  const std::string dir = OVT_METRIC_EXAMPLE_DIR;
  json doc;
  REQUIRE(invoke_json({"plugins", "--metrics", "--plugin-dir", dir, "-f", "json"}, doc).code == 0);
  const json* msad = find_plugin(doc, "msad");
  REQUIRE(msad != nullptr);
  CHECK(msad->at("kind") == "metric");
  CHECK(msad->at("version") == "1.0.0");
  CHECK(msad->at("license") == "MIT");
  CHECK(msad->at("abi_version") == 1);
  CHECK(msad->at("path") == dir + "/libovt_metric_msad" + kExt);
  CHECK(doc.at("result").at("search_paths")[0] == dir);
  CHECK(has_code(doc, "VQ-PLUG-0001", "Error") == false);
  const Result t = invoke({"plugins", "--metrics", "--plugin-dir", dir, "-f", "text"});
  CHECK(t.code == 0);
  CHECK(t.out.find("msad") != std::string::npos);
  CHECK(t.out.find("metric") != std::string::npos);
  // --check loads every file of the directory: the example passes.
  json checked;
  CHECK(invoke_json({"plugins", "--check", "--metrics", "--plugin-dir", dir, "-f", "json"}, checked).code == 0);
}

TEST_CASE("ovt plugins --check passes a directory of good plugins and warns about a duplicate id",
          "[cli][plugins][fast]") {
  json doc;
  CHECK(
      invoke_json(
          {"plugins", "--check", "--plugin-dir", mock_dir("mock"), "--plugin-dir", mock_dir("mock_dup"), "--json"}, doc)
          .code == 0);
  CHECK(doc.at("status") == "OK");
  CHECK(has_code(doc, "ANA-PLG-0002", "Warning"));
  REQUIRE(find_plugin(doc, "mock") != nullptr);
  CHECK(find_plugin(doc, "mock")->at("path") == mock_dir("mock") + "/libovt_plugin_mock" + kExt);  // first wins
}

TEST_CASE("ovt plugins text table has the §12.2.14 columns; --verbose adds the digest and search paths",
          "[cli][plugins][fast]") {
  const std::string dir = mock_dir("mock");
  const Result r = invoke({"plugins", "--plugin-dir", dir, "--analysis", "-f", "text"});
  REQUIRE(r.code == 0);
  CHECK(r.out.rfind("id ", 0) == 0);
  for (const char* cell : {"kind", "codec", "version", "licence", "abi", "path", "mock", "analysis", "H264", "1.0.0",
                           "LGPL-2.1-or-later"}) {
    CHECK(r.out.find(cell) != std::string::npos);
  }
  CHECK(r.out.find(dir + "/libovt_plugin_mock" + kExt) != std::string::npos);
  CHECK(r.out.find("psnr") == std::string::npos);  // --analysis leaves the metrics out
  CHECK(r.out.find("search paths:") == std::string::npos);
  const Result v = invoke({"plugins", "--plugin-dir", dir, "--analysis", "--verbose", "-f", "text"});
  REQUIRE(v.code == 0);
  for (const char* cell : {"sha256", "qp,bits_x8", "synthetic test plugin"}) {
    CHECK(v.out.find(cell) != std::string::npos);
  }
  CHECK(v.out.find("search paths:\n  " + dir) != std::string::npos);
}

TEST_CASE("ovt plugins --metrics lists the built-in metrics; --verbose json carries the SHA-256 of a loaded file",
          "[cli][plugins][fast]") {
  json mdoc;
  REQUIRE(invoke_json({"plugins", "--metrics", "-f", "json"}, mdoc).code == 0);
  REQUIRE(!mdoc.at("result").at("plugins").empty());
  for (const json& p : mdoc.at("result").at("plugins")) {
    CHECK(p.at("kind") == "metric");
    CHECK(p.at("codec") == "Unknown");
  }
  REQUIRE(find_plugin(mdoc, "psnr") != nullptr);
  CHECK(find_plugin(mdoc, "psnr")->at("path") == "(built-in)");
  json vdoc;
  REQUIRE(
      invoke_json({"plugins", "--plugin-dir", mock_dir("mock"), "--verbose", "--compact", "-f", "json"}, vdoc).code ==
      0);
  const json* mock = find_plugin(vdoc, "mock");
  REQUIRE(mock != nullptr);
  const std::string sha = mock->at("sha256");
  CHECK(sha.size() == 64);
  CHECK(std::all_of(sha.begin(), sha.end(), [](unsigned char c) { return std::isxdigit(c) != 0; }));
  CHECK(mock->at("grid_fields") == json::array({"qp", "bits_x8"}));
  CHECK(mock->at("plane_stages").is_array());
  CHECK(mock->at("plane_stages").empty());
  CHECK(mock->at("notes") == "synthetic test plugin (core/tests/analysis/mock_plugin)");
  REQUIRE(find_plugin(vdoc, "psnr") != nullptr);
  CHECK(find_plugin(vdoc, "psnr")->at("sha256").get<std::string>().empty());  // built-in: no file to hash
}

TEST_CASE("ovt plugins --decoders lists nothing yet and says so with CLI-0012", "[cli][plugins][fast]") {
  json doc;
  CHECK(invoke_json({"plugins", "--decoders", "-f", "json"}, doc).code == 0);
  CHECK(doc.at("result").at("plugins").empty());
  CHECK(has_code(doc, "CLI-0012", "Info"));
}

TEST_CASE("ovt plugins fb output is an OVTFBS stream with a PluginList record; csv is CLI-0002",
          "[cli][plugins][fast]") {
  const Result r = invoke({"plugins", "--plugin-dir", mock_dir("mock"), "-f", "fb"});
  REQUIRE(r.code == 0);
  constexpr std::array<char, 8> kMagic = {'O', 'V', 'T', 'F', 'B', 'S', 0x01, 0x00};
  REQUIRE(r.out.size() > kMagic.size());
  CHECK(std::equal(kMagic.begin(), kMagic.end(), r.out.begin()));
  for (const char* needle : {"OVTE", "OVTP", "libovt_plugin_mock"}) {
    CHECK(r.out.find(needle) != std::string::npos);
  }
  const Result c = invoke({"plugins", "-f", "csv"});
  CHECK(c.code == 2);
  CHECK(c.err.find("CLI-0002") != std::string::npos);
}

// FR-GEN-010 (WI-1.515): `ovt --version` lists the loaded plugins with id, version and licence, the same values as
// `ovt plugins`; the list is not empty because the mock plugin directory is on OVT_PLUGIN_PATH.
TEST_CASE("ovt --version lists the mock plugin with its id, version and licence", "[cli][plugins][fast]") {
  const ScopedEnv env("OVT_PLUGIN_PATH", mock_dir("mock"));
  json doc;
  const Result r = invoke({"--version", "--format", "json"});
  REQUIRE(r.code == 0);
  doc = json::parse(r.out);
  REQUIRE_FALSE(doc.at("plugins").empty());
  const auto it = std::find_if(doc.at("plugins").begin(), doc.at("plugins").end(),
                               [](const json& p) { return p.at("id") == "mock"; });
  REQUIRE(it != doc.at("plugins").end());
  CHECK(it->at("version") == "1.0.0");
  CHECK(it->at("license") == "LGPL-2.1-or-later");
  const Result text = invoke({"--version", "--format", "text"});
  CHECK(text.out.find("\nplugins:\n  mock 1.0.0 (LGPL-2.1-or-later)\n") != std::string::npos);
}
