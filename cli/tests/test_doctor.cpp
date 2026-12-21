// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-4.544: `ovt doctor` (chapter 12 §12.2.16) run in-process through ovt::cli::run(). The plugin host is a process
// singleton, so each test case runs as its own process under ctest.
// Acceptance test 1 = "--no-gpu in CI"; acceptance test 2 = "no HEVC plugin".

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app.h"
#include "completions.h"

namespace {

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

json parse_ok(const Result& r) {
  REQUIRE(r.code == 0);
  return json::parse(r.out);
}

bool has_plugin(const json& doc, std::string_view kind, std::string_view codec) {
  const json& plugins = doc.at("result").at("plugins").at("plugins");
  return std::any_of(plugins.begin(), plugins.end(),
                     [&](const json& p) { return p.at("kind") == kind && p.at("codec") == codec; });
}

const json* find_diag(const json& doc, std::string_view code, std::string_view needle) {
  for (const json& d : doc.at("diagnostics")) {
    if (d.at("code") == code && d.at("message").get<std::string>().find(needle) != std::string::npos) {
      return &d;
    }
  }
  return nullptr;
}

}  // namespace

// Acceptance test 1.
TEST_CASE("ovt doctor --no-gpu -f json exits 0 with gpu_json == {}", "[cli][doctor][fast]") {
  const json doc = parse_ok(invoke({"doctor", "--no-gpu", "-f", "json"}));
  CHECK(doc.at("command") == "doctor");
  const json& result = doc.at("result");
  CHECK(result.at("gpu_json") == "{}");
  CHECK(result.at("displays_json") == "[]");
  CHECK_FALSE(result.at("cpu_features").empty());
  CHECK(json::parse(result.at("build_json").get<std::string>()).contains("version"));
  CHECK(result.at("cache").contains("dir"));
  CHECK(result.at("plugins").contains("search_paths"));
}

// Acceptance test 2: the Warning follows the plugin list, so it holds on a machine that has the plugin too.
TEST_CASE("ovt doctor reports DEC-PLUGIN-0001 for a missing analysis plugin", "[cli][doctor][fast]") {
  const json doc = parse_ok(invoke({"doctor", "--no-gpu", "-f", "json"}));
  for (const char* codec : {"H264", "H265"}) {
    const std::string name = std::string(codec) == "H264" ? "h264" : "h265";
    const json* d = find_diag(doc, "DEC-PLUGIN-0001", name);
    if (has_plugin(doc, "analysis", codec)) {
      CHECK(d == nullptr);
    } else {
      REQUIRE(d != nullptr);
      CHECK(d->at("severity") == "Warning");
      CHECK(d->at("message") == "decoder plugin not installed (" + name + ")");
    }
  }
}

TEST_CASE("ovt doctor probes every codec at 1080p and 4K", "[cli][doctor][fast]") {
  const json doc = parse_ok(invoke({"doctor", "--no-gpu", "-f", "json"}));
  const json& rows = doc.at("result").at("hw_decoders");
  REQUIRE(rows.size() >= 6);
  for (const char* prefix :
       {"h264 1080p: ", "h264 2160p: ", "h265 1080p: ", "h265 2160p: ", "av1 1080p: ", "av1 2160p: "}) {
    const auto it = std::find_if(rows.begin(), rows.end(),
                                 [&](const json& r) { return r.get<std::string>().rfind(prefix, 0) == 0; });
    REQUIRE(it != rows.end());
    const std::string line = it->get<std::string>().substr(std::string_view(prefix).size());
    CHECK((line.rfind("ok", 0) == 0 || line.rfind("unavailable", 0) == 0 || line.rfind("fail", 0) == 0));
  }
}

TEST_CASE("ovt doctor lists the OVT_ variables", "[cli][doctor][fast]") {
  REQUIRE(setenv("OVT_DOCTOR_TEST", "1", 1) == 0);  // NOLINT(concurrency-mt-unsafe)
  const json doc = parse_ok(invoke({"doctor", "--no-gpu", "-f", "json"}));
  const json& env = doc.at("result").at("env");
  CHECK(std::find(env.begin(), env.end(), json("OVT_DOCTOR_TEST=1")) != env.end());
  CHECK(std::all_of(env.begin(), env.end(), [](const json& e) { return e.get<std::string>().rfind("OVT_", 0) == 0; }));
}

// The GPU probe never fails the command: on a machine with or without Vulkan the exit status is 0 and gpu_json says
// what was found.
TEST_CASE("ovt doctor with the GPU probe exits 0", "[cli][doctor][fast]") {
  // The probe runs in a re-executed `ovt`; this test binary is not one.
  REQUIRE(setenv("OVT_DOCTOR_SELF", OVT_CLI_TEST_OVT_EXE, 1) == 0);  // NOLINT(concurrency-mt-unsafe)
  const json doc = parse_ok(invoke({"doctor", "-f", "json"}));
  const json gpu = json::parse(doc.at("result").at("gpu_json").get<std::string>());
  REQUIRE(gpu.is_object());
  CHECK(gpu.contains("available"));
  // CI sets OVT_REQUIRE_VULKAN where lavapipe is installed: there the device must have been found.
  if (std::getenv("OVT_REQUIRE_VULKAN") != nullptr) {  // NOLINT(concurrency-mt-unsafe)
    INFO("gpu_json: " << gpu.dump());
    CHECK(gpu.at("available") == true);
    CHECK_FALSE(gpu.at("devices").empty());
    CHECK(find_diag(doc, "CLI-0012", "gpu is not available") == nullptr);
  }
  CHECK(json::parse(doc.at("result").at("displays_json").get<std::string>()).is_array());
}

TEST_CASE("ovt doctor --format text prints the sections", "[cli][doctor][fast]") {
  const Result r = invoke({"doctor", "--no-gpu", "-f", "text"});
  CHECK(r.code == 0);
  for (const char* heading :
       {"build", "plugins", "hardware decoders", "gpu", "cpu features:", "environment", "cache"}) {
    CHECK(r.out.find(heading) != std::string::npos);
  }
}

TEST_CASE("ovt doctor accepts text and json only", "[cli][doctor][fast]") {
  CHECK(invoke({"doctor", "--no-gpu", "-f", "csv"}).code == 2);
  CHECK(invoke({"doctor", "--no-gpu", "-f", "fb"}).code == 2);
}

TEST_CASE("ovt doctor --decode-test decodes with every available decoder", "[cli][doctor][fast]") {
  const std::string file = std::string(OVT_CLI_TEST_CORE_DATA_DIR) + "/container_stream/av1.ivf";
  const json doc = parse_ok(invoke({"doctor", "--no-gpu", "--decode-test", file, "-f", "json"}));
  const json& rows = doc.at("result").at("hw_decoders");
  CHECK(std::any_of(rows.begin(), rows.end(), [](const json& r) {
    const std::string s = r.get<std::string>();
    return s.rfind("decode-test ", 0) == 0 && s.find(": ok ") != std::string::npos &&
           s.find(" fps") != std::string::npos;
  }));
}

TEST_CASE("ovt doctor --decode-test with a missing file is a warning, not a failure", "[cli][doctor][fast]") {
  const json doc =
      parse_ok(invoke({"doctor", "--no-gpu", "--decode-test", "/nonexistent/ovt-doctor.mp4", "-f", "json"}));
  const json* d = find_diag(doc, "CLI-0009", "/nonexistent/ovt-doctor.mp4");
  REQUIRE(d != nullptr);
  CHECK(d->at("severity") == "Warning");
}
